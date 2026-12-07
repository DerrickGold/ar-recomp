package ir

// AnnotateRdnmiReads supplies an instruction PC for fixed-address reads that
// can touch RDNMI. Actual hardware selection still depends on the live bank.
func AnnotateRdnmiReads(ops []Op, pc uint32) {
	for i, operation := range ops {
		read, ok := operation.(Read)
		if !ok || read.Seg.Index != nil {
			continue
		}
		if read.Seg.Kind != AbsoluteBank && read.Seg.Kind != Long {
			continue
		}
		const rdnmi = 0x4210
		if read.Seg.Offset == rdnmi || (read.Width == 2 && read.Seg.Offset == rdnmi-1) {
			read.SitePC = pc & 0xffffff
			ops[i] = read
		}
	}
}
