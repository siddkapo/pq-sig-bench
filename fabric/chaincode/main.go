// Command bench-chaincode is the benchmark's chaincode, run as a service: the
// peer connects to it at the address in its package's connection.json.
//
// Its one function, put KEY VALUE, writes VALUE to KEY without reading
// anything, so transactions with distinct keys never conflict. It signs
// nothing, so every variant runs the same binary.
package main

import (
	"log"
	"os"

	"github.com/hyperledger/fabric-chaincode-go/v2/shim"
	"github.com/hyperledger/fabric-protos-go-apiv2/peer"
)

type bench struct{}

func (bench) Init(shim.ChaincodeStubInterface) *peer.Response {
	return shim.Success(nil)
}

func (bench) Invoke(stub shim.ChaincodeStubInterface) *peer.Response {
	function, args := stub.GetFunctionAndParameters()
	if function != "put" || len(args) != 2 {
		return shim.Error("usage: put KEY VALUE")
	}
	if err := stub.PutState(args[0], []byte(args[1])); err != nil {
		return shim.Error(err.Error())
	}
	return shim.Success(nil)
}

func main() {
	server := &shim.ChaincodeServer{
		CCID:     os.Getenv("CHAINCODE_ID"),
		Address:  os.Getenv("CHAINCODE_SERVER_ADDRESS"),
		CC:       bench{},
		TLSProps: shim.TLSProperties{Disabled: true},
	}
	if server.CCID == "" || server.Address == "" {
		log.Fatal("set CHAINCODE_ID and CHAINCODE_SERVER_ADDRESS")
	}
	log.Fatal(server.Start())
}
