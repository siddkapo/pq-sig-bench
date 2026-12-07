package main

import (
	"crypto/rand"
	"crypto/sha256"
	"encoding/csv"
	"flag"
	"fmt"
	"io"
	"os"
	"runtime"
	"strconv"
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

type result struct {
	name                    string
	security                securityLevel
	publicSize, privateSize int
	signatureTotal          float64
	signatureMin            int
	signatureMax            int
	keygen, sign, verify    float64
}

type benchmark func(message []byte, iterations int) (result, error)

func newBenchmark[Public, Private any](
	name string,
	security securityLevel,
	generate func() (Public, Private, error),
	sign func(Private, []byte) ([]byte, error),
	verify func(Public, []byte, []byte) bool,
	sizes func(Public, Private) (int, int, error),
) benchmark {
	return func(message []byte, iterations int) (result, error) {
		r := result{name: name, security: security}
		for i := 0; i < iterations; i++ {
			start := time.Now()
			publicKey, privateKey, err := generate()
			r.keygen += float64(time.Since(start).Nanoseconds())
			if err != nil {
				return r, fmt.Errorf("%s sample %d key generation: %w", name, i+1, err)
			}

			start = time.Now()
			signature, err := sign(privateKey, message)
			r.sign += float64(time.Since(start).Nanoseconds())
			if err != nil {
				return r, fmt.Errorf("%s sample %d signing: %w", name, i+1, err)
			}

			start = time.Now()
			valid := verify(publicKey, message, signature)
			r.verify += float64(time.Since(start).Nanoseconds())
			if !valid {
				return r, fmt.Errorf("%s sample %d verification failed", name, i+1)
			}

			length := len(signature)
			if i == 0 {
				r.publicSize, r.privateSize, err = sizes(publicKey, privateKey)
				if err != nil {
					return r, fmt.Errorf("%s key encoding: %w", name, err)
				}
				r.signatureMin, r.signatureMax = length, length
			}
			r.signatureMin = min(r.signatureMin, length)
			r.signatureMax = max(r.signatureMax, length)
			r.signatureTotal += float64(length)
		}
		return r, nil
	}
}

func run(messageBytes, iterations int, output, metadata io.Writer) error {
	if messageBytes <= 0 || iterations <= 0 {
		return fmt.Errorf("-message-bytes and -iterations must be positive")
	}

	message := make([]byte, messageBytes)
	if _, err := rand.Read(message); err != nil {
		return fmt.Errorf("generate shared message: %w", err)
	}
	fmt.Fprintf(metadata, "Message: %d bytes, SHA-256 %x\n", len(message), sha256.Sum256(message))
	fmt.Fprintf(metadata, "Samples per scheme: %d, Go: %s, Platform: %s/%s, liboqs: %s\n",
		iterations, runtime.Version(), runtime.GOOS, runtime.GOARCH, liboqsVersion())

	benchmarks := goBenchmarks()
	falcon, cleanup, err := falconBenchmarks()
	if err != nil {
		return err
	}
	defer cleanup()
	benchmarks = append(benchmarks, falcon...)

	writer := csv.NewWriter(output)
	if err := writer.Write([]string{
		"scheme", "classical_security_bits", "nist_pqc_category", "samples", "message_bytes",
		"public_key_bytes", "private_key_bytes",
		"signature_bytes_mean", "signature_bytes_min", "signature_bytes_max",
		"keygen_ms_mean", "sign_ms_mean", "verify_ms_mean",
	}); err != nil {
		return err
	}
	mean := func(total float64) string {
		return strconv.FormatFloat(total/(1000.0*float64(iterations)), 'f', 2, 64)
	}
	for _, measure := range benchmarks {
		r, err := measure(message, iterations)
		if err != nil {
			return err
		}
		category := ""
		if r.security.nistCategory != 0 {
			category = strconv.Itoa(r.security.nistCategory)
		}
		if err := writer.Write([]string{
			r.name, strconv.Itoa(r.security.classicalBits), category,
			strconv.Itoa(iterations), strconv.Itoa(messageBytes),
			strconv.Itoa(r.publicSize), strconv.Itoa(r.privateSize),
			mean(r.signatureTotal), strconv.Itoa(r.signatureMin), strconv.Itoa(r.signatureMax),
			mean(r.keygen), mean(r.sign), mean(r.verify),
		}); err != nil {
			return err
		}
	}
	writer.Flush()
	return writer.Error()
}

func main() {
	messageBytes := flag.Int("message-bytes", 1024, "size of the shared random message in bytes")
	iterations := flag.Int("iterations", 5, "key generation, signing, and verification samples per scheme")
	flag.Parse()
	if flag.NArg() != 0 {
		flag.Usage()
		os.Exit(2)
	}
	if err := run(*messageBytes, *iterations, os.Stdout, os.Stderr); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
