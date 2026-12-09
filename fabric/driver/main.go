// Command bench-driver offers transactions to a Fabric Gateway at fixed rates. It
// records when each transaction was endorsed, submitted and committed, and the
// size of every committed transaction.
//
// It sends open loop: each transaction starts on schedule, whether or not
// earlier ones have finished. For every rate in -rates it warms up for -warmup,
// measures for -duration, then waits up to -drain for outstanding transactions.
//
// It signs with Fabric's own file-based signer (cmd/common/signer) from the
// Fabric source it is compiled against. That signer hashes ECDSA messages itself
// and signs Falcon messages whole, so the Gateway client must not prehash.
//
// Output, in -out:
//
//	run.json          settings and host
//	steps.csv         one row per rate: schedule and counts
//	transactions.csv  one row per transaction sent: timestamps and outcome
//	blocks.csv        one row per block the Gateway's peer delivers
//	tx_sizes.csv      one row per transaction in those blocks: bytes, split by field
package main

import (
	"context"
	"crypto/rand"
	"crypto/x509"
	"encoding/csv"
	"encoding/hex"
	"encoding/json"
	"flag"
	"fmt"
	"log"
	"net"
	"os"
	"os/signal"
	"path/filepath"
	"runtime"
	"slices"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"

	"github.com/hyperledger/fabric-gateway/pkg/client"
	"github.com/hyperledger/fabric-gateway/pkg/hash"
	"github.com/hyperledger/fabric-protos-go-apiv2/common"
	"github.com/hyperledger/fabric-protos-go-apiv2/peer"
	"github.com/hyperledger/fabric/cmd/common/signer"
	"google.golang.org/grpc"
	"google.golang.org/grpc/credentials"
	"google.golang.org/protobuf/proto"
	"google.golang.org/protobuf/reflect/protoreflect"
)

type config struct {
	label       string
	peer        string
	tlsCA       string
	mspID       string
	cert        string
	key         string
	channel     string
	chaincode   string
	rates       []float64
	warmup      time.Duration
	duration    time.Duration
	drain       time.Duration
	valueBytes  int
	connections int
	maxInflight int64
	out         string
}

func parseFlags() config {
	var c config
	var rates string
	flag.StringVar(&c.label, "label", "", "free text recorded in run.json, such as the variant")
	flag.StringVar(&c.peer, "peer", "", "Gateway peer endpoint, host:port")
	flag.StringVar(&c.tlsCA, "tls-ca", "", "PEM file of the Gateway peer's TLS CA")
	flag.StringVar(&c.mspID, "msp-id", "", "client MSP ID")
	flag.StringVar(&c.cert, "cert", "", "client signing certificate (PEM)")
	flag.StringVar(&c.key, "key", "", "client private key (PEM, ECDSA or Falcon)")
	flag.StringVar(&c.channel, "channel", "bench", "channel name")
	flag.StringVar(&c.chaincode, "chaincode", "bench", "chaincode name")
	flag.StringVar(&rates, "rates", "100", "comma-separated offered rates, in transactions per second")
	flag.DurationVar(&c.warmup, "warmup", time.Minute, "time at each rate before measuring")
	flag.DurationVar(&c.duration, "duration", 5*time.Minute, "measured time at each rate")
	flag.DurationVar(&c.drain, "drain", 2*time.Minute, "longest wait for outstanding transactions after each rate")
	flag.IntVar(&c.valueBytes, "value-bytes", 100, "bytes written per transaction")
	flag.IntVar(&c.connections, "connections", 8, "gRPC connections to the Gateway, used in turn")
	flag.Int64Var(&c.maxInflight, "max-inflight", 20000, "outstanding transactions above which scheduled sends are skipped and counted")
	flag.StringVar(&c.out, "out", "", "output directory")
	flag.Parse()

	for _, required := range []struct{ name, value string }{
		{"peer", c.peer}, {"tls-ca", c.tlsCA}, {"msp-id", c.mspID}, {"cert", c.cert}, {"key", c.key}, {"out", c.out},
	} {
		if required.value == "" {
			log.Fatalf("-%s is required", required.name)
		}
	}
	for _, field := range strings.Split(rates, ",") {
		rate, err := strconv.ParseFloat(strings.TrimSpace(field), 64)
		if err != nil || rate <= 0 {
			log.Fatalf("-rates: %q is not a positive number", field)
		}
		c.rates = append(c.rates, rate)
	}
	if c.connections < 1 || c.valueBytes < 1 || c.maxInflight < 1 {
		log.Fatal("-connections, -value-bytes and -max-inflight must be positive")
	}
	return c
}

func main() {
	log.SetFlags(log.LstdFlags | log.Lmicroseconds)
	cfg := parseFlags()
	if err := os.MkdirAll(cfg.out, 0o755); err != nil {
		log.Fatal(err)
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	if err := run(ctx, cfg); err != nil {
		log.Fatal(err)
	}
}

// gateway is one gRPC connection with its own Gateway client and signer.
type gateway struct {
	conn     *grpc.ClientConn
	gw       *client.Gateway
	contract *client.Contract
}

// lockedSigner serializes signing on one key, so the driver never relies on a
// native signer being safe for concurrent use. Each connection has its own.
type lockedSigner struct {
	mu     sync.Mutex
	signer *signer.Signer
}

func (s *lockedSigner) Sign(message []byte) ([]byte, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.signer.Sign(message)
}

// pemIdentity is the client identity the Gateway client puts in transactions:
// the MSP ID and the certificate exactly as cryptogen wrote it.
type pemIdentity struct {
	mspID string
	cert  []byte
}

func (id pemIdentity) MspID() string       { return id.mspID }
func (id pemIdentity) Credentials() []byte { return id.cert }

func dial(cfg config) (*gateway, error) {
	caPEM, err := os.ReadFile(cfg.tlsCA)
	if err != nil {
		return nil, err
	}
	pool := x509.NewCertPool()
	if !pool.AppendCertsFromPEM(caPEM) {
		return nil, fmt.Errorf("no certificate in %s", cfg.tlsCA)
	}
	host, _, err := net.SplitHostPort(cfg.peer)
	if err != nil {
		return nil, err
	}
	conn, err := grpc.NewClient("dns:///"+cfg.peer, grpc.WithTransportCredentials(credentials.NewClientTLSFromCert(pool, host)))
	if err != nil {
		return nil, err
	}
	certPEM, err := os.ReadFile(cfg.cert)
	if err != nil {
		return nil, err
	}
	s, err := signer.NewSigner(signer.Config{MSPID: cfg.mspID, IdentityPath: cfg.cert, KeyPath: cfg.key})
	if err != nil {
		return nil, fmt.Errorf("load signer: %w", err)
	}
	gw, err := client.Connect(pemIdentity{cfg.mspID, certPEM},
		client.WithSign((&lockedSigner{signer: s}).Sign),
		client.WithHash(hash.NONE),
		client.WithClientConnection(conn),
	)
	if err != nil {
		return nil, err
	}
	return &gateway{conn: conn, gw: gw, contract: gw.GetNetwork(cfg.channel).GetContract(cfg.chaincode)}, nil
}

type txRecord struct {
	step        int
	rate        float64
	phase       string
	txID        string
	sentNs      int64
	endorsedNs  int64
	submittedNs int64
	committedNs int64
	status      string
	err         string
}

type stepRow struct {
	step, sent, sentMeasured, skipped                      int64
	rate                                                   float64
	startNs, measureStartNs, measureEndNs, endNs, inflight int64
}

// stepStats collects what the console summary of a step needs.
type stepStats struct {
	mu        sync.Mutex
	latencies []time.Duration // measured, VALID
	committed int64           // VALID, committed inside the measurement window
	failed    int64           // measured, not VALID
}

type driver struct {
	cfg      config
	sendCtx  context.Context // canceled to abandon outstanding transactions
	runID    string
	value    string
	gateways []*gateway
	next     int
	inflight atomic.Int64
	wg       sync.WaitGroup
	records  chan txRecord
	stats    []*stepStats
	windows  [][2]int64
}

func run(ctx context.Context, cfg config) error {
	sendCtx, cancelSends := context.WithCancel(context.Background())
	defer cancelSends()
	d := &driver{cfg: cfg, sendCtx: sendCtx, runID: randomHex(4), value: randomHex((cfg.valueBytes + 1) / 2)[:cfg.valueBytes]}
	for range cfg.connections {
		g, err := dial(cfg)
		if err != nil {
			return err
		}
		defer g.conn.Close()
		defer g.gw.Close()
		d.gateways = append(d.gateways, g)
	}
	if err := writeRunJSON(cfg); err != nil {
		return err
	}

	// Blocks: listen from the next block on, before the first transaction.
	listenCtx, stopListening := context.WithCancel(context.Background())
	defer stopListening()
	blocks, err := d.gateways[0].gw.GetNetwork(cfg.channel).BlockEvents(listenCtx)
	if err != nil {
		return fmt.Errorf("block events: %w", err)
	}
	listenerDone := make(chan error, 1)
	go func() { listenerDone <- writeBlocks(cfg.out, blocks) }()

	d.records = make(chan txRecord, 1<<16)
	writerDone := make(chan error, 1)
	go func() { writerDone <- d.writeTransactions() }()

	stepsFile, err := os.Create(filepath.Join(cfg.out, "steps.csv"))
	if err != nil {
		return err
	}
	defer stepsFile.Close()
	steps := csv.NewWriter(stepsFile)
	_ = steps.Write([]string{"step", "rate", "start_ns", "measure_start_ns", "measure_end_ns", "end_ns", "sent", "sent_measured", "skipped", "outstanding_after_drain"})

	time.Sleep(2 * time.Second) // let the block stream attach
	log.Printf("%s: sending to %s over %d connections, run %s", cfg.label, cfg.peer, cfg.connections, d.runID)
	for step, rate := range cfg.rates {
		if ctx.Err() != nil {
			break
		}
		row := d.runStep(ctx, step, rate)
		_ = steps.Write([]string{
			itoa(row.step), ftoa(row.rate), itoa(row.startNs), itoa(row.measureStartNs), itoa(row.measureEndNs),
			itoa(row.endNs), itoa(row.sent), itoa(row.sentMeasured), itoa(row.skipped), itoa(row.inflight),
		})
		steps.Flush()
		d.report(row)
	}

	// Give transactions still outstanding after the last drain one more drain
	// period, then abandon them.
	deadline := time.Now().Add(cfg.drain)
	for d.inflight.Load() > 0 && time.Now().Before(deadline) && ctx.Err() == nil {
		time.Sleep(100 * time.Millisecond)
	}
	cancelSends()
	d.wg.Wait()
	close(d.records)
	if err := <-writerDone; err != nil {
		return err
	}
	time.Sleep(3 * time.Second) // let the last blocks arrive
	stopListening()
	if err := <-listenerDone; err != nil {
		return err
	}
	return steps.Error()
}

func (d *driver) runStep(ctx context.Context, step int, rate float64) stepRow {
	stats := &stepStats{}
	d.stats = append(d.stats, stats)
	start := time.Now()
	measureStart := start.Add(d.cfg.warmup)
	measureEnd := measureStart.Add(d.cfg.duration)
	d.windows = append(d.windows, [2]int64{measureStart.UnixNano(), measureEnd.UnixNano()})
	row := stepRow{step: int64(step), rate: rate, startNs: start.UnixNano(), measureStartNs: measureStart.UnixNano(), measureEndNs: measureEnd.UnixNano()}
	log.Printf("step %d: %g tx/s, %s warm-up, %s measured", step, rate, d.cfg.warmup, d.cfg.duration)

	// Every millisecond, start the transactions that are due by now, so the
	// average rate stays exact however long each tick takes.
	ticker := time.NewTicker(time.Millisecond)
	var issued int64
loop:
	for {
		select {
		case <-ctx.Done():
			break loop
		case now := <-ticker.C:
			if !now.Before(measureEnd) {
				break loop
			}
			due := int64(now.Sub(start).Seconds() * rate)
			for ; issued < due; issued++ {
				if d.inflight.Load() >= d.cfg.maxInflight {
					row.skipped++
					continue
				}
				phase := "warmup"
				if !time.Now().Before(measureStart) {
					phase = "measure"
					row.sentMeasured++
				}
				row.sent++
				g := d.gateways[d.next%len(d.gateways)]
				d.next++
				d.inflight.Add(1)
				d.wg.Add(1)
				go d.send(g, txRecord{step: step, rate: rate, phase: phase}, fmt.Sprintf("%s-%d-%d", d.runID, step, issued))
			}
		}
	}
	ticker.Stop()

	deadline := time.Now().Add(d.cfg.drain)
	for d.inflight.Load() > 0 && time.Now().Before(deadline) && ctx.Err() == nil {
		time.Sleep(100 * time.Millisecond)
	}
	row.inflight = d.inflight.Load()
	row.endNs = time.Now().UnixNano()
	return row
}

func (d *driver) send(g *gateway, rec txRecord, key string) {
	defer d.wg.Done()
	defer d.inflight.Add(-1)
	defer func() { d.done(rec) }()

	rec.sentNs = time.Now().UnixNano()
	proposal, err := g.contract.NewProposal("put", client.WithArguments(key, d.value))
	if err != nil {
		rec.status, rec.err = "PROPOSAL_ERROR", err.Error()
		return
	}
	rec.txID = proposal.TransactionID()
	endorseCtx, cancel := context.WithTimeout(d.sendCtx, time.Minute)
	defer cancel()
	transaction, err := proposal.EndorseWithContext(endorseCtx)
	rec.endorsedNs = time.Now().UnixNano()
	if err != nil {
		rec.status, rec.err = "ENDORSE_ERROR", err.Error()
		return
	}
	submitCtx, cancel := context.WithTimeout(d.sendCtx, time.Minute)
	defer cancel()
	commit, err := transaction.SubmitWithContext(submitCtx)
	rec.submittedNs = time.Now().UnixNano()
	if err != nil {
		rec.status, rec.err = "SUBMIT_ERROR", err.Error()
		return
	}
	statusCtx, cancel := context.WithTimeout(d.sendCtx, 10*time.Minute)
	defer cancel()
	status, err := commit.StatusWithContext(statusCtx)
	rec.committedNs = time.Now().UnixNano()
	if err != nil {
		rec.status, rec.err = "STATUS_ERROR", err.Error()
		return
	}
	rec.status = status.Code.String()
}

func (d *driver) done(rec txRecord) {
	stats := d.stats[rec.step]
	window := d.windows[rec.step]
	stats.mu.Lock()
	if rec.status == "VALID" {
		if rec.phase == "measure" {
			stats.latencies = append(stats.latencies, time.Duration(rec.committedNs-rec.sentNs))
		}
		if rec.committedNs >= window[0] && rec.committedNs < window[1] {
			stats.committed++
		}
	} else if rec.phase == "measure" {
		stats.failed++
	}
	stats.mu.Unlock()
	d.records <- rec
}

// report prints a quick summary of a step; analysis/summarize.py computes the
// reported numbers from the CSV files.
func (d *driver) report(row stepRow) {
	stats := d.stats[row.step]
	stats.mu.Lock()
	defer stats.mu.Unlock()
	seconds := d.cfg.duration.Seconds()
	slices.Sort(stats.latencies)
	log.Printf("step %d: offered %g tx/s, sent %.1f tx/s, committed %.1f tx/s, failed %d, skipped %d, latency p50 %s p95 %s p99 %s, outstanding %d",
		row.step, row.rate, float64(row.sentMeasured)/seconds, float64(stats.committed)/seconds, stats.failed, row.skipped,
		percentile(stats.latencies, 0.50), percentile(stats.latencies, 0.95), percentile(stats.latencies, 0.99), row.inflight)
}

func percentile(sorted []time.Duration, p float64) time.Duration {
	if len(sorted) == 0 {
		return 0
	}
	return sorted[int(p*float64(len(sorted)-1))].Round(time.Millisecond)
}

func (d *driver) writeTransactions() error {
	f, err := os.Create(filepath.Join(d.cfg.out, "transactions.csv"))
	if err != nil {
		return err
	}
	defer f.Close()
	w := csv.NewWriter(f)
	_ = w.Write([]string{"step", "rate", "phase", "tx_id", "sent_ns", "endorsed_ns", "submitted_ns", "committed_ns", "status", "error"})
	for rec := range d.records {
		_ = w.Write([]string{
			strconv.Itoa(rec.step), ftoa(rec.rate), rec.phase, rec.txID,
			itoa(rec.sentNs), itoa(rec.endorsedNs), itoa(rec.submittedNs), itoa(rec.committedNs),
			rec.status, firstLine(rec.err),
		})
	}
	w.Flush()
	return w.Error()
}

// writeBlocks records every block and every transaction in it until the stream ends.
func writeBlocks(out string, blocks <-chan *common.Block) error {
	bf, err := os.Create(filepath.Join(out, "blocks.csv"))
	if err != nil {
		return err
	}
	defer bf.Close()
	tf, err := os.Create(filepath.Join(out, "tx_sizes.csv"))
	if err != nil {
		return err
	}
	defer tf.Close()
	bw, tw := csv.NewWriter(bf), csv.NewWriter(tf)
	_ = bw.Write([]string{"block", "received_ns", "transactions", "valid", "bytes"})
	_ = tw.Write([]string{"block", "index", "tx_id", "status", "bytes", "creator_bytes", "client_signature_bytes",
		"endorsements", "endorser_bytes", "endorsement_signature_bytes", "aggregate_bytes"})
	for block := range blocks {
		received := time.Now().UnixNano()
		filter := block.GetMetadata().GetMetadata()[common.BlockMetadataIndex_TRANSACTIONS_FILTER]
		valid := 0
		for i, envelope := range block.GetData().GetData() {
			code := peer.TxValidationCode_INVALID_OTHER_REASON
			if i < len(filter) {
				code = peer.TxValidationCode(filter[i])
			}
			if code == peer.TxValidationCode_VALID {
				valid++
			}
			s := measure(envelope)
			_ = tw.Write([]string{
				itoa(int64(block.GetHeader().GetNumber())), strconv.Itoa(i), s.txID, code.String(), strconv.Itoa(len(envelope)),
				strconv.Itoa(s.creator), strconv.Itoa(s.clientSignature), strconv.Itoa(s.endorsements),
				strconv.Itoa(s.endorsers), strconv.Itoa(s.endorsementSignatures), strconv.Itoa(s.aggregate),
			})
		}
		_ = bw.Write([]string{
			itoa(int64(block.GetHeader().GetNumber())), itoa(received), strconv.Itoa(len(block.GetData().GetData())),
			strconv.Itoa(valid), strconv.Itoa(proto.Size(block)),
		})
		bw.Flush()
		tw.Flush()
	}
	if err := bw.Error(); err != nil {
		return err
	}
	return tw.Error()
}

type txSize struct {
	txID                                           string
	creator, clientSignature                       int
	endorsements, endorsers, endorsementSignatures int
	aggregate                                      int
}

// measure splits a transaction's bytes by field. What it can't parse stays zero;
// the remainder of a transaction is headers, proposal, read-write set and response.
func measure(envelopeBytes []byte) txSize {
	var s txSize
	envelope := &common.Envelope{}
	payload := &common.Payload{}
	if proto.Unmarshal(envelopeBytes, envelope) != nil || proto.Unmarshal(envelope.GetPayload(), payload) != nil {
		return s
	}
	s.clientSignature = len(envelope.GetSignature())
	channelHeader := &common.ChannelHeader{}
	if proto.Unmarshal(payload.GetHeader().GetChannelHeader(), channelHeader) == nil {
		s.txID = channelHeader.GetTxId()
	}
	signatureHeader := &common.SignatureHeader{}
	if proto.Unmarshal(payload.GetHeader().GetSignatureHeader(), signatureHeader) == nil {
		s.creator = len(signatureHeader.GetCreator())
	}
	transaction := &peer.Transaction{}
	if proto.Unmarshal(payload.GetData(), transaction) != nil {
		return s
	}
	for _, action := range transaction.GetActions() {
		// Each action repeats the proposal's signature header, so the client's
		// identity is in a transaction twice.
		actionHeader := &common.SignatureHeader{}
		if proto.Unmarshal(action.GetHeader(), actionHeader) == nil {
			s.creator += len(actionHeader.GetCreator())
		}
		actionPayload := &peer.ChaincodeActionPayload{}
		if proto.Unmarshal(action.GetPayload(), actionPayload) != nil {
			continue
		}
		endorsed := actionPayload.GetAction()
		for _, endorsement := range endorsed.GetEndorsements() {
			s.endorsements++
			s.endorsers += len(endorsement.GetEndorser())
			s.endorsementSignatures += len(endorsement.GetSignature())
		}
		s.aggregate += extraBytes(endorsed)
	}
	return s
}

// extraBytes counts the bytes fields of a ChaincodeEndorsedAction other than its
// proposal response payload (1) and endorsements (2): in the aggregating
// variants, the aggregate signature. Fabric source without that field leaves it
// as unknown bytes, which count too.
func extraBytes(action *peer.ChaincodeEndorsedAction) int {
	if action == nil {
		return 0
	}
	n := len(action.ProtoReflect().GetUnknown())
	action.ProtoReflect().Range(func(field protoreflect.FieldDescriptor, value protoreflect.Value) bool {
		if field.Number() > 2 && field.Kind() == protoreflect.BytesKind && !field.IsList() {
			n += len(value.Bytes())
		}
		return true
	})
	return n
}

func writeRunJSON(cfg config) error {
	host, _ := os.Hostname()
	rates := make([]string, len(cfg.rates))
	for i, r := range cfg.rates {
		rates[i] = ftoa(r)
	}
	info := map[string]any{
		"label": cfg.label, "host": host, "started": time.Now().Format(time.RFC3339),
		"peer": cfg.peer, "msp_id": cfg.mspID, "channel": cfg.channel, "chaincode": cfg.chaincode,
		"rates": rates, "warmup_seconds": cfg.warmup.Seconds(), "duration_seconds": cfg.duration.Seconds(),
		"drain_seconds": cfg.drain.Seconds(), "value_bytes": cfg.valueBytes, "connections": cfg.connections,
		"max_inflight": cfg.maxInflight, "go": runtime.Version(), "cpus": runtime.NumCPU(),
	}
	b, err := json.MarshalIndent(info, "", "  ")
	if err != nil {
		return err
	}
	return os.WriteFile(filepath.Join(cfg.out, "run.json"), append(b, '\n'), 0o644)
}

func randomHex(n int) string {
	b := make([]byte, n)
	if _, err := rand.Read(b); err != nil {
		panic(err)
	}
	return hex.EncodeToString(b)
}

func firstLine(s string) string {
	if i := strings.IndexByte(s, '\n'); i >= 0 {
		s = s[:i]
	}
	if len(s) > 300 {
		s = s[:300]
	}
	return s
}

func itoa(n int64) string   { return strconv.FormatInt(n, 10) }
func ftoa(f float64) string { return strconv.FormatFloat(f, 'f', -1, 64) }
