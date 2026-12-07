// Package graph implements shared graph algorithms for compiler analyses.
package graph

// Components returns the strongly connected components of a dense, integer
// graph. Every successor must be an index into successors.
func Components(successors [][]int) [][]int {
	type vertex struct {
		index, low int
		onStack    bool
	}
	vertices := make([]vertex, len(successors))
	var stack []int
	var components [][]int
	next := 1
	var visit func(int)
	visit = func(node int) {
		v := &vertices[node]
		v.index, v.low, v.onStack = next, next, true
		next++
		stack = append(stack, node)
		for _, successor := range successors[node] {
			target := &vertices[successor]
			if target.index == 0 {
				visit(successor)
				v.low = min(v.low, target.low)
			} else if target.onStack {
				v.low = min(v.low, target.index)
			}
		}
		if v.low != v.index {
			return
		}
		var component []int
		for {
			last := stack[len(stack)-1]
			stack = stack[:len(stack)-1]
			vertices[last].onStack = false
			component = append(component, last)
			if last == node {
				break
			}
		}
		components = append(components, component)
	}
	for node := range vertices {
		if vertices[node].index == 0 {
			visit(node)
		}
	}
	return components
}
