package main

import (
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"encoding"

	"github.com/cloudflare/circl/sign"
	"github.com/cloudflare/circl/sign/mldsa/mldsa44"
	"github.com/cloudflare/circl/sign/mldsa/mldsa65"
	"github.com/cloudflare/circl/sign/mldsa/mldsa87"
	"github.com/cloudflare/circl/sign/slhdsa"
)

func goBenchmarks() []benchmark {
	benchmarks := []benchmark{
		ecdsaBenchmark(),
		newBenchmark("Ed25519", securityLevel{classicalBits: 128},
			func() (ed25519.PublicKey, ed25519.PrivateKey, error) { return ed25519.GenerateKey(rand.Reader) },
			func(key ed25519.PrivateKey, message []byte) ([]byte, error) {
				return ed25519.Sign(key, message), nil
			},
			ed25519.Verify,
			func(publicKey ed25519.PublicKey, privateKey ed25519.PrivateKey) (int, int, error) {
				return len(publicKey), len(privateKey), nil
			},
		),
	}
	for _, variant := range []struct {
		scheme   sign.Scheme
		security securityLevel
	}{
		{mldsa44.Scheme(), nistCategory2},
		{mldsa65.Scheme(), nistCategory3},
		{mldsa87.Scheme(), nistCategory5},
	} {
		scheme := variant.scheme
		benchmarks = append(benchmarks, newBenchmark(scheme.Name(), variant.security, scheme.GenerateKey,
			func(key sign.PrivateKey, message []byte) ([]byte, error) {
				return scheme.Sign(key, message, nil), nil
			},
			func(key sign.PublicKey, message, signature []byte) bool {
				return scheme.Verify(key, message, signature, nil)
			},
			encodedSizes[sign.PublicKey, sign.PrivateKey],
		))
	}
	for _, variant := range []struct {
		id       slhdsa.ID
		security securityLevel
	}{
		{slhdsa.SHA2_128s, nistCategory1}, {slhdsa.SHA2_128f, nistCategory1},
		{slhdsa.SHA2_192s, nistCategory3}, {slhdsa.SHA2_192f, nistCategory3},
		{slhdsa.SHA2_256s, nistCategory5}, {slhdsa.SHA2_256f, nistCategory5},
		{slhdsa.SHAKE_128s, nistCategory1}, {slhdsa.SHAKE_128f, nistCategory1},
		{slhdsa.SHAKE_192s, nistCategory3}, {slhdsa.SHAKE_192f, nistCategory3},
		{slhdsa.SHAKE_256s, nistCategory5}, {slhdsa.SHAKE_256f, nistCategory5},
	} {
		id := variant.id
		benchmarks = append(benchmarks, newBenchmark(id.String(), variant.security,
			func() (slhdsa.PublicKey, slhdsa.PrivateKey, error) {
				return slhdsa.GenerateKey(rand.Reader, id)
			},
			func(key slhdsa.PrivateKey, message []byte) ([]byte, error) {
				return slhdsa.SignRandomized(&key, rand.Reader, slhdsa.NewMessage(message), nil)
			},
			func(key slhdsa.PublicKey, message, signature []byte) bool {
				return slhdsa.Verify(&key, slhdsa.NewMessage(message), signature, nil)
			},
			encodedSizes[slhdsa.PublicKey, slhdsa.PrivateKey],
		))
	}
	return benchmarks
}

func ecdsaBenchmark() benchmark {
	return newBenchmark("ECDSA-P256-SHA256", securityLevel{classicalBits: 128},
		func() (*ecdsa.PublicKey, *ecdsa.PrivateKey, error) {
			key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
			if err != nil {
				return nil, nil, err
			}
			return &key.PublicKey, key, nil
		},
		func(key *ecdsa.PrivateKey, message []byte) ([]byte, error) {
			digest := sha256.Sum256(message)
			return ecdsa.SignASN1(rand.Reader, key, digest[:])
		},
		func(key *ecdsa.PublicKey, message, signature []byte) bool {
			digest := sha256.Sum256(message)
			return ecdsa.VerifyASN1(key, digest[:], signature)
		},
		func(publicKey *ecdsa.PublicKey, privateKey *ecdsa.PrivateKey) (int, int, error) {
			publicBytes, err := publicKey.Bytes()
			if err != nil {
				return 0, 0, err
			}
			privateBytes, err := privateKey.Bytes()
			return len(publicBytes), len(privateBytes), err
		},
	)
}

func encodedSizes[Public, Private encoding.BinaryMarshaler](publicKey Public, privateKey Private) (int, int, error) {
	publicBytes, err := publicKey.MarshalBinary()
	if err != nil {
		return 0, 0, err
	}
	privateBytes, err := privateKey.MarshalBinary()
	return len(publicBytes), len(privateBytes), err
}
