package main

import (
	"crypto/rand"
	"crypto/sha256"
	"encoding/csv"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"math"
	"os"
	"path/filepath"
	"runtime"
	"slices"
	"strconv"
	"strings"
	"time"
)

type securityLevel struct {
	classicalBits int
	nistCategory  int
}

var (
	nistCategory1 = securityLevel{classicalBits: 128, nistCategory: 1}
	nistCategory2 = securityLevel{classicalBits: 128, nistCategory: 2}
	nistCategory3 = securityLevel{classicalBits: 192, nistCategory: 3}
	nistCategory5 = securityLevel{classicalBits: 256, nistCategory: 5}
)

// settings decide how many samples each scheme gets. After the untimed
// warm-up, a scheme keeps sampling until it has at least minSamples samples
// and minTime of measured time, and stops at maxSamples.
type settings struct {
	warmup     int
	minSamples int
	maxSamples int
	minTime    time.Duration
}

// sample is one key generation, signing, and verification with a fresh key pair.
type sample struct {
	keygen, sign, verify time.Duration
	signatureBytes       int
}

type result struct {
	security                securityLevel
	publicSize, privateSize int
	samples                 []sample
}

type benchmark struct {
	name    string
	measure func(message []byte, cfg settings) (result, error)
}

func newBenchmark[Public, Private any](
	name string,
	security securityLevel,
	generate func() (Public, Private, error),
	sign func(Private, []byte) ([]byte, error),
	verify func(Public, []byte, []byte) bool,
	sizes func(Public, Private) (int, int, error),
) benchmark {
	once := func(message []byte) (s sample, publicKey Public, privateKey Private, err error) {
		start := time.Now()
		publicKey, privateKey, err = generate()
		s.keygen = time.Since(start)
		if err != nil {
			return s, publicKey, privateKey, fmt.Errorf("key generation: %w", err)
		}

		start = time.Now()
		signature, err := sign(privateKey, message)
		s.sign = time.Since(start)
		if err != nil {
			return s, publicKey, privateKey, fmt.Errorf("signing: %w", err)
		}

		start = time.Now()
		valid := verify(publicKey, message, signature)
		s.verify = time.Since(start)
		if !valid {
			return s, publicKey, privateKey, errors.New("verification failed")
		}
		s.signatureBytes = len(signature)
		return s, publicKey, privateKey, nil
	}

	return benchmark{name: name, measure: func(message []byte, cfg settings) (result, error) {
		// Untimed runs absorb one-time costs such as table setup and cold caches.
		for i := 0; i < cfg.warmup; i++ {
			if _, _, _, err := once(message); err != nil {
				return result{}, fmt.Errorf("%s warm-up %d: %w", name, i+1, err)
			}
		}
		// Collect garbage from earlier work now rather than during timed samples.
		runtime.GC()

		r := result{security: security}
		var measured time.Duration
		for len(r.samples) < cfg.maxSamples && (len(r.samples) < cfg.minSamples || measured < cfg.minTime) {
			s, publicKey, privateKey, err := once(message)
			if err != nil {
				return r, fmt.Errorf("%s sample %d: %w", name, len(r.samples)+1, err)
			}
			if len(r.samples) == 0 {
				r.publicSize, r.privateSize, err = sizes(publicKey, privateKey)
				if err != nil {
					return r, fmt.Errorf("%s key encoding: %w", name, err)
				}
			}
			r.samples = append(r.samples, s)
			measured += s.keygen + s.sign + s.verify
		}
		return r, nil
	}}
}

// stats summarizes one operation's timings in microseconds.
type stats struct {
	mean, median, p95, stddev float64
}

func summarize(samples []sample, operation func(sample) time.Duration) stats {
	values := make([]float64, len(samples))
	var sum float64
	for i, s := range samples {
		values[i] = float64(operation(s).Nanoseconds()) / 1000
		sum += values[i]
	}
	slices.Sort(values)
	mean := sum / float64(len(values))
	var squares float64
	for _, v := range values {
		squares += (v - mean) * (v - mean)
	}
	var stddev float64
	if len(values) > 1 {
		stddev = math.Sqrt(squares / float64(len(values)-1))
	}
	return stats{mean: mean, median: percentile(values, 0.50), p95: percentile(values, 0.95), stddev: stddev}
}

// percentile interpolates linearly between the two nearest ranks of sorted values.
func percentile(sorted []float64, p float64) float64 {
	position := p * float64(len(sorted)-1)
	lower := int(position)
	if lower+1 >= len(sorted) {
		return sorted[len(sorted)-1]
	}
	return sorted[lower] + (position-float64(lower))*(sorted[lower+1]-sorted[lower])
}

type metadata struct {
	RunID           string  `json:"run_id"`
	Complete        bool    `json:"complete"`
	Started         string  `json:"started"`
	Finished        string  `json:"finished,omitempty"`
	DurationSeconds float64 `json:"duration_seconds,omitempty"`
	Host            string  `json:"host"`
	SlurmJobID      string  `json:"slurm_job_id,omitempty"`
	CPUModel        string  `json:"cpu_model,omitempty"`
	CPUsAllowed     string  `json:"cpus_allowed,omitempty"`
	LoadAverage     string  `json:"load_average_at_start,omitempty"`
	GoVersion       string  `json:"go_version"`
	Platform        string  `json:"platform"`
	GOMAXPROCS      int     `json:"gomaxprocs"`
	LiboqsVersion   string  `json:"liboqs_version"`
	MessageBytes    int     `json:"message_bytes"`
	MessageSHA256   string  `json:"message_sha256"`
	WarmupSamples   int     `json:"warmup_samples"`
	MinSamples      int     `json:"min_samples"`
	MaxSamples      int     `json:"max_samples"`
	MinTimeSeconds  float64 `json:"min_time_seconds"`
	Schemes         int     `json:"schemes"`
}

func writeMetadata(path string, m metadata) error {
	data, err := json.MarshalIndent(m, "", "  ")
	if err != nil {
		return err
	}
	return os.WriteFile(path, append(data, '\n'), 0o644)
}

// procValue returns the text after "key:" on the first matching line of a
// Linux /proc file, or "" when the file or line is missing.
func procValue(path, key string) string {
	data, err := os.ReadFile(path)
	if err != nil {
		return ""
	}
	for _, line := range strings.Split(string(data), "\n") {
		name, value, found := strings.Cut(line, ":")
		if found && strings.TrimSpace(name) == key {
			return strings.TrimSpace(value)
		}
	}
	return ""
}

func loadAverage() string {
	data, err := os.ReadFile("/proc/loadavg")
	if err != nil {
		return ""
	}
	fields := strings.Fields(string(data))
	return strings.Join(fields[:min(3, len(fields))], " ")
}

func createCSV(path string, header []string) (*os.File, *csv.Writer, error) {
	file, err := os.Create(path)
	if err != nil {
		return nil, nil, err
	}
	writer := csv.NewWriter(file)
	if err := writer.Write(header); err != nil {
		file.Close()
		return nil, nil, err
	}
	return file, writer, nil
}

func formatMicroseconds(value float64) string {
	return strconv.FormatFloat(value, 'f', 2, 64)
}

// run measures every scheme and writes the results to a new directory inside
// resultsDir. It returns that directory, which holds partial results if run fails.
func run(cfg settings, messageBytes int, resultsDir string, progress io.Writer) (string, error) {
	if messageBytes <= 0 || cfg.minSamples <= 0 || cfg.maxSamples < cfg.minSamples || cfg.warmup < 0 || cfg.minTime < 0 {
		return "", errors.New("need -message-bytes > 0, -min-samples > 0, -max-samples >= -min-samples, -warmup >= 0, and -min-time >= 0")
	}

	message := make([]byte, messageBytes)
	if _, err := rand.Read(message); err != nil {
		return "", fmt.Errorf("generate shared message: %w", err)
	}
	digest := sha256.Sum256(message)

	benchmarks := goBenchmarks()
	falcon, cleanup, err := falconBenchmarks()
	if err != nil {
		return "", err
	}
	defer cleanup()
	benchmarks = append(benchmarks, falcon...)

	started := time.Now()
	host, _ := os.Hostname()
	host, _, _ = strings.Cut(host, ".")
	runID := started.Format("2006-01-02_150405") + "_" + host
	dir := filepath.Join(resultsDir, runID)
	if err := os.MkdirAll(resultsDir, 0o755); err != nil {
		return "", err
	}
	if err := os.Mkdir(dir, 0o755); err != nil {
		return "", err
	}

	meta := metadata{
		RunID:          runID,
		Started:        started.Format(time.RFC3339),
		Host:           host,
		SlurmJobID:     os.Getenv("SLURM_JOB_ID"),
		CPUModel:       procValue("/proc/cpuinfo", "model name"),
		CPUsAllowed:    procValue("/proc/self/status", "Cpus_allowed_list"),
		LoadAverage:    loadAverage(),
		GoVersion:      runtime.Version(),
		Platform:       runtime.GOOS + "/" + runtime.GOARCH,
		GOMAXPROCS:     runtime.GOMAXPROCS(0),
		LiboqsVersion:  liboqsVersion(),
		MessageBytes:   messageBytes,
		MessageSHA256:  hex.EncodeToString(digest[:]),
		WarmupSamples:  cfg.warmup,
		MinSamples:     cfg.minSamples,
		MaxSamples:     cfg.maxSamples,
		MinTimeSeconds: cfg.minTime.Seconds(),
		Schemes:        len(benchmarks),
	}
	metadataPath := filepath.Join(dir, "metadata.json")
	if err := writeMetadata(metadataPath, meta); err != nil {
		return dir, err
	}

	operations := []struct {
		name    string
		measure func(sample) time.Duration
	}{
		{"keygen", func(s sample) time.Duration { return s.keygen }},
		{"sign", func(s sample) time.Duration { return s.sign }},
		{"verify", func(s sample) time.Duration { return s.verify }},
	}
	summaryHeader := []string{
		"scheme", "classical_security_bits", "nist_pqc_category", "samples", "message_bytes",
		"public_key_bytes", "private_key_bytes",
		"signature_bytes_mean", "signature_bytes_min", "signature_bytes_max",
	}
	for _, operation := range operations {
		for _, statistic := range []string{"mean", "median", "p95", "stddev"} {
			summaryHeader = append(summaryHeader, operation.name+"_us_"+statistic)
		}
	}
	summaryFile, summary, err := createCSV(filepath.Join(dir, "summary.csv"), summaryHeader)
	if err != nil {
		return dir, err
	}
	defer summaryFile.Close()
	samplesFile, samples, err := createCSV(filepath.Join(dir, "samples.csv"),
		[]string{"scheme", "sample", "keygen_ns", "sign_ns", "verify_ns", "signature_bytes"})
	if err != nil {
		return dir, err
	}
	defer samplesFile.Close()

	fmt.Fprintf(progress, "Results: %s\n", dir)
	fmt.Fprintf(progress, "Message: %d bytes, SHA-256 %x\n", messageBytes, digest)
	fmt.Fprintf(progress, "Go: %s, Platform: %s, liboqs: %s\n", meta.GoVersion, meta.Platform, meta.LiboqsVersion)
	fmt.Fprintf(progress, "Per scheme: %d warm-up samples, then at least %d samples and %s of measured time (at most %d samples)\n",
		cfg.warmup, cfg.minSamples, cfg.minTime, cfg.maxSamples)

	for i, b := range benchmarks {
		fmt.Fprintf(progress, "[%2d/%d] %-20s ", i+1, len(benchmarks), b.name)
		schemeStart := time.Now()
		r, err := b.measure(message, cfg)
		if err != nil {
			fmt.Fprintln(progress)
			return dir, err
		}
		fmt.Fprintf(progress, "%6d samples in %6.1f s\n", len(r.samples), time.Since(schemeStart).Seconds())

		signatureMin, signatureMax, signatureTotal := r.samples[0].signatureBytes, 0, 0
		for j, s := range r.samples {
			signatureMin = min(signatureMin, s.signatureBytes)
			signatureMax = max(signatureMax, s.signatureBytes)
			signatureTotal += s.signatureBytes
			if err := samples.Write([]string{
				b.name, strconv.Itoa(j + 1),
				strconv.FormatInt(s.keygen.Nanoseconds(), 10),
				strconv.FormatInt(s.sign.Nanoseconds(), 10),
				strconv.FormatInt(s.verify.Nanoseconds(), 10),
				strconv.Itoa(s.signatureBytes),
			}); err != nil {
				return dir, err
			}
		}

		category := ""
		if r.security.nistCategory != 0 {
			category = strconv.Itoa(r.security.nistCategory)
		}
		row := []string{
			b.name, strconv.Itoa(r.security.classicalBits), category,
			strconv.Itoa(len(r.samples)), strconv.Itoa(messageBytes),
			strconv.Itoa(r.publicSize), strconv.Itoa(r.privateSize),
			strconv.FormatFloat(float64(signatureTotal)/float64(len(r.samples)), 'f', 2, 64),
			strconv.Itoa(signatureMin), strconv.Itoa(signatureMax),
		}
		for _, operation := range operations {
			st := summarize(r.samples, operation.measure)
			row = append(row, formatMicroseconds(st.mean), formatMicroseconds(st.median),
				formatMicroseconds(st.p95), formatMicroseconds(st.stddev))
		}
		if err := summary.Write(row); err != nil {
			return dir, err
		}

		// Flush after each scheme so an interrupted run keeps what it finished.
		for _, writer := range []*csv.Writer{samples, summary} {
			writer.Flush()
			if err := writer.Error(); err != nil {
				return dir, err
			}
		}
	}

	for _, file := range []*os.File{samplesFile, summaryFile} {
		if err := file.Close(); err != nil {
			return dir, err
		}
	}
	finished := time.Now()
	meta.Complete = true
	meta.Finished = finished.Format(time.RFC3339)
	meta.DurationSeconds = math.Round(finished.Sub(started).Seconds()*10) / 10
	return dir, writeMetadata(metadataPath, meta)
}

func main() {
	var cfg settings
	messageBytes := flag.Int("message-bytes", 1024, "size of the shared random message in bytes")
	flag.IntVar(&cfg.warmup, "warmup", 2, "untimed samples per scheme before measuring")
	flag.IntVar(&cfg.minSamples, "min-samples", 10, "minimum timed samples per scheme")
	flag.IntVar(&cfg.maxSamples, "max-samples", 10000, "maximum timed samples per scheme")
	flag.DurationVar(&cfg.minTime, "min-time", 2*time.Second, "minimum measured time per scheme, such as 500ms or 2s")
	resultsDir := flag.String("results-dir", "results", "directory that receives one subdirectory per run")
	flag.Parse()
	if flag.NArg() != 0 {
		flag.Usage()
		os.Exit(2)
	}
	dir, err := run(cfg, *messageBytes, *resultsDir, os.Stderr)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		if dir != "" {
			fmt.Fprintf(os.Stderr, "Partial results kept in %s\n", dir)
		}
		os.Exit(1)
	}
	fmt.Println(dir)
}
