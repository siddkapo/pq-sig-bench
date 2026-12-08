// Package aggregation wraps LaZer's native Falcon-512 aggregation API.
// Install the native library with `make install-aggfalcon` and add its
// lib/pkgconfig directory to PKG_CONFIG_PATH before building this package.
// Calls run in process.
package aggregation

/*
#cgo pkg-config: aggfalcon
#include <stdlib.h>
#include "agg_falcon.h"
*/
import "C"

import (
	"errors"
	"fmt"
	"unsafe"
)

type Mode uint8

const (
	ModeNaive      Mode = C.LAZER_FALCON_NAIVE
	ModePublicSalt Mode = C.LAZER_FALCON_AGG_PUB_SALT
	ModeDefault    Mode = C.LAZER_FALCON_DEFAULT
	ModeAllSalts   Mode = C.LAZER_FALCON_AGG_ALL // Reserved, returns ErrUnsupported.
)

var (
	ErrBadArgument   = errors.New("invalid aggregation argument")
	ErrBadFormat     = errors.New("invalid aggregate format")
	ErrBadSignature  = errors.New("signature or proof verification failed")
	ErrUnsupported   = errors.New("unsupported aggregation mode")
	ErrResourceLimit = errors.New("aggregation resource limit exceeded")
	ErrOutOfMemory   = errors.New("native allocation failed")
	ErrBackend       = errors.New("aggregation backend failed")
)

// PublicInput contains the raw liboqs Falcon-512 key and exact signed message.
type PublicInput struct {
	PublicKey []byte
	Message   []byte
}

type Endorsement struct {
	PublicInput PublicInput
	Signature   []byte
}

// AggregateSignature includes the envelope and public salts. Naive mode carries
// individual signatures. The returned bytes are owned by Go.
type AggregateSignature []byte

func status(code C.int) error {
	switch code {
	case C.LAZER_FALCON_OK:
		return nil
	case C.LAZER_FALCON_BAD_ARGUMENT:
		return ErrBadArgument
	case C.LAZER_FALCON_BAD_FORMAT:
		return ErrBadFormat
	case C.LAZER_FALCON_BAD_SIGNATURE:
		return ErrBadSignature
	case C.LAZER_FALCON_UNSUPPORTED:
		return ErrUnsupported
	case C.LAZER_FALCON_RESOURCE_LIMIT:
		return ErrResourceLimit
	case C.LAZER_FALCON_OUT_OF_MEMORY:
		return ErrOutOfMemory
	default:
		return fmt.Errorf("%w (status %d)", ErrBackend, int(code))
	}
}

// nativeMemory owns all input allocations for one synchronous call.
type nativeMemory struct{ allocations []unsafe.Pointer }

func (m *nativeMemory) free() {
	for _, p := range m.allocations {
		C.free(p)
	}
}

func (m *nativeMemory) copy(data []byte) (*C.uint8_t, error) {
	if len(data) == 0 {
		return nil, nil
	}
	p := C.malloc(C.size_t(len(data)))
	if p == nil {
		return nil, ErrOutOfMemory
	}
	m.allocations = append(m.allocations, p)
	copy(unsafe.Slice((*byte)(p), len(data)), data)
	return (*C.uint8_t)(p), nil
}

func (m *nativeMemory) entries(count int) ([]C.lazer_falcon_entry, error) {
	if count == 0 {
		return nil, ErrBadArgument
	}
	size := int(C.sizeof_lazer_falcon_entry)
	if count > int(^uint(0)>>1)/size {
		return nil, ErrResourceLimit
	}
	p := C.calloc(C.size_t(count), C.size_t(size))
	if p == nil {
		return nil, ErrOutOfMemory
	}
	m.allocations = append(m.allocations, p)
	return unsafe.Slice((*C.lazer_falcon_entry)(p), count), nil
}

func (m *nativeMemory) public(entry *C.lazer_falcon_entry, input PublicInput) error {
	var err error
	entry.public_key, err = m.copy(input.PublicKey)
	if err != nil {
		return err
	}
	entry.public_key_len = C.size_t(len(input.PublicKey))
	entry.message, err = m.copy(input.Message)
	entry.message_len = C.size_t(len(input.Message))
	return err
}

// Aggregate verifies the endorsements and produces a serialized aggregate.
// Callers must keep input slices immutable until the call returns.
func Aggregate(mode Mode, endorsements []Endorsement) (AggregateSignature, error) {
	var memory nativeMemory
	defer memory.free()
	entries, err := memory.entries(len(endorsements))
	if err != nil {
		return nil, err
	}
	for i, endorsement := range endorsements {
		if err = memory.public(&entries[i], endorsement.PublicInput); err != nil {
			return nil, err
		}
		entries[i].signature, err = memory.copy(endorsement.Signature)
		if err != nil {
			return nil, err
		}
		entries[i].signature_len = C.size_t(len(endorsement.Signature))
	}
	var proof C.lazer_falcon_bytes
	defer C.lazer_falcon_bytes_free(&proof)
	if err = status(C.aggregate(C.lazer_falcon_mode(mode), &entries[0], C.size_t(len(entries)), &proof)); err != nil {
		return nil, err
	}
	if uint64(proof.len) > uint64(^uint(0)>>1) {
		return nil, ErrResourceLimit
	}
	result := make(AggregateSignature, int(proof.len))
	copy(result, unsafe.Slice((*byte)(unsafe.Pointer(proof.data)), int(proof.len)))
	return result, nil
}

// Verify returns nil for a valid aggregate. Inputs must be in aggregation order.
// Callers must keep inputs and aggregate immutable until the call returns.
func Verify(mode Mode, inputs []PublicInput, aggregate AggregateSignature) error {
	var memory nativeMemory
	defer memory.free()
	entries, err := memory.entries(len(inputs))
	if err != nil {
		return err
	}
	for i, input := range inputs {
		if err = memory.public(&entries[i], input); err != nil {
			return err
		}
	}
	proof, err := memory.copy(aggregate)
	if err != nil {
		return err
	}
	return status(C.verify(C.lazer_falcon_mode(mode), &entries[0], C.size_t(len(entries)), proof, C.size_t(len(aggregate))))
}
