package aggregation

import (
	"encoding/json"
	"errors"
	"os"
	"testing"
)

func TestLiboqs(t *testing.T) {
	data, err := os.ReadFile("testdata/liboqs.json")
	if err != nil {
		t.Fatal(err)
	}
	var endorsements []Endorsement
	if err = json.Unmarshal(data, &endorsements); err != nil {
		t.Fatal(err)
	}
	inputs := make([]PublicInput, len(endorsements))
	for i := range inputs {
		inputs[i] = endorsements[i].PublicInput
	}
	for _, mode := range []Mode{ModeNaive, ModeDefault, ModePublicSalt} {
		proof, err := Aggregate(mode, endorsements)
		if err != nil {
			t.Fatal(mode, err)
		}
		if err = Verify(mode, inputs, proof); err != nil {
			t.Fatal(mode, err)
		}
		if err = Verify(mode, inputs, proof[:len(proof)-1]); err == nil {
			t.Fatal("accepted truncated proof")
		}
		inputs[1].Message[0] ^= 1
		if err = Verify(mode, inputs, proof); err == nil {
			t.Fatal("accepted altered message")
		}
		inputs[1].Message[0] ^= 1
	}
	for _, mode := range []Mode{ModeAllSalts, 0, 255} {
		wanted := ErrBadArgument
		if mode == ModeAllSalts {
			wanted = ErrUnsupported
		}
		if _, err = Aggregate(mode, endorsements); !errors.Is(err, wanted) {
			t.Fatal(err)
		}
		if err = Verify(mode, inputs, nil); !errors.Is(err, wanted) {
			t.Fatal(err)
		}
	}
	if _, err = Aggregate(ModeNaive, nil); !errors.Is(err, ErrBadArgument) {
		t.Fatal(err)
	}
	endorsements[0].Signature[1] ^= 1
	if _, err = Aggregate(ModePublicSalt, endorsements); !errors.Is(err, ErrBadSignature) {
		t.Fatal(err)
	}
}
