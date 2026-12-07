package main

/*
#cgo pkg-config: liboqs
#include <oqs/oqs.h>
#include <stdlib.h>
*/
import "C"

import (
	"fmt"
	"unsafe"
)

func liboqsVersion() string {
	return C.GoString(C.OQS_version())
}

func falconBenchmarks() ([]benchmark, func(), error) {
	C.OQS_init()
	var algorithms []*C.OQS_SIG
	cleanup := func() {
		for _, algorithm := range algorithms {
			C.OQS_SIG_free(algorithm)
		}
		C.OQS_destroy()
	}

	var benchmarks []benchmark
	for _, variant := range []struct {
		name     string
		security securityLevel
	}{
		{"Falcon-512", nistCategory1},
		{"Falcon-1024", nistCategory5},
		{"Falcon-padded-512", nistCategory1},
		{"Falcon-padded-1024", nistCategory5},
	} {
		name := variant.name
		cname := C.CString(name)
		algorithm := C.OQS_SIG_new(cname)
		C.free(unsafe.Pointer(cname))
		if algorithm == nil {
			cleanup()
			return nil, nil, fmt.Errorf("liboqs could not initialize %s; ensure all four Falcon variants are enabled", name)
		}
		algorithms = append(algorithms, algorithm)
		benchmarks = append(benchmarks, falconBenchmark(name, variant.security, algorithm))
	}
	return benchmarks, cleanup, nil
}

func falconBenchmark(name string, security securityLevel, algorithm *C.OQS_SIG) benchmark {
	return newBenchmark(name, security,
		func() ([]byte, []byte, error) {
			publicKey := make([]byte, int(algorithm.length_public_key))
			privateKey := make([]byte, int(algorithm.length_secret_key))
			status := C.OQS_SIG_keypair(algorithm, oqsBytes(publicKey), oqsBytes(privateKey))
			if status != C.OQS_SUCCESS {
				return nil, nil, fmt.Errorf("liboqs keypair failed with status %d", status)
			}
			return publicKey, privateKey, nil
		},
		func(privateKey, message []byte) ([]byte, error) {
			signature := make([]byte, int(algorithm.length_signature))
			var length C.size_t
			status := C.OQS_SIG_sign(algorithm, oqsBytes(signature), &length,
				oqsBytes(message), C.size_t(len(message)), oqsBytes(privateKey))
			if status != C.OQS_SUCCESS {
				return nil, fmt.Errorf("liboqs sign failed with status %d", status)
			}
			return signature[:int(length)], nil
		},
		func(publicKey, message, signature []byte) bool {
			return C.OQS_SIG_verify(algorithm, oqsBytes(message), C.size_t(len(message)),
				oqsBytes(signature), C.size_t(len(signature)), oqsBytes(publicKey)) == C.OQS_SUCCESS
		},
		func(publicKey, privateKey []byte) (int, int, error) {
			return len(publicKey), len(privateKey), nil
		},
	)
}

func oqsBytes(data []byte) *C.uint8_t {
	return (*C.uint8_t)(unsafe.Pointer(unsafe.SliceData(data)))
}
