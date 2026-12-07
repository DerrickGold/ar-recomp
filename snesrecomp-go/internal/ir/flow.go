package ir

import (
	"encoding/json"
	"fmt"
	"strings"
)

// EdgeKind names the role of a guest successor before lowering it to a host
// label, an entry call, or a runtime dispatch.
type EdgeKind uint8

const (
	FlowNext EdgeKind = iota
	FlowTaken
	FlowJump
	FlowResume
	FlowDispatch
)

type FlowEdge struct {
	Kind EdgeKind
	// Target is a routine-local block index, or -1 for an external edge.
	Target int
	PC     uint32
	M, X   uint8
}

// FrameOwner records the activation affected by a return or call. A native
// region borrows its entry wrapper's activation.
type FrameOwner uint8

const (
	NoFrame FrameOwner = iota
	CallerFrame
	CalleeFrame
	InterruptFrame
)

type FlowExit struct {
	Frame  FrameOwner
	Edges  []FlowEdge
	Call   *Call
	Return *Return
	// Opaque marks control that requires game hooks, computed targets or
	// another emission contract outside the closed local graph.
	Opaque bool
}

type FlowBlock struct {
	PC           uint32
	M, X         uint8
	Instructions [][]Op
	Exit         FlowExit
}

type RoutineFlow struct {
	Entry  int
	Blocks []FlowBlock
}

// OperationKey is an exact typed key: operation kind, value IDs, constant
// payloads and ordered effects are all part of the identity. Callers can
// canonicalize IDs or bind parameters before obtaining the key.
func OperationKey(ops []Op) string {
	var key strings.Builder
	for _, operation := range ops {
		fields, err := json.Marshal(operation)
		if err != nil {
			panic(fmt.Sprintf("cannot encode IR operation %T: %v", operation, err))
		}
		fmt.Fprintf(&key, "%T:%s\n", operation, fields)
	}
	return key.String()
}
