module fabric-bench/driver

go 1.26.4

require (
	github.com/hyperledger/fabric v0.0.0-00010101000000-000000000000
	github.com/hyperledger/fabric-gateway v1.13.0
	github.com/hyperledger/fabric-protos-go-apiv2 v0.3.7
	google.golang.org/grpc v1.84.0
	google.golang.org/protobuf v1.36.12
)

require (
	github.com/hyperledger/fabric-lib-go v1.1.3 // indirect
	github.com/miekg/pkcs11 v1.1.2 // indirect
	github.com/mitchellh/mapstructure v1.5.0 // indirect
	github.com/pkg/errors v0.9.1 // indirect
	github.com/sykesm/zap-logfmt v0.0.4 // indirect
	go.uber.org/multierr v1.11.0 // indirect
	go.uber.org/zap v1.28.0 // indirect
	golang.org/x/net v0.61.0 // indirect
	golang.org/x/sys v0.49.0 // indirect
	golang.org/x/text v0.43.0 // indirect
	google.golang.org/genproto/googleapis/rpc v0.0.0-20260706201446-f0a921348800 // indirect
)

// scripts/build-tools.sh builds a copy of this module per variant, with this
// replace pointed at that variant's Fabric source and that source's own replaces.
replace github.com/hyperledger/fabric => ../src/fabric-classic
