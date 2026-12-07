package codegen

import (
	"fmt"

	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

var registerField = map[ir.Reg]string{
	ir.A: "cpu->A", ir.B: "((uint8)((cpu->A >> 8) & 0xFF))",
	ir.X: "cpu->X", ir.Y: "cpu->Y", ir.S: "cpu->S", ir.D: "cpu->D",
	ir.DB: "cpu->DB", ir.PB: "cpu->PB", ir.P: "cpu->P",
	ir.M: "cpu->m_flag", ir.XF: "cpu->x_flag", ir.E: "cpu->emulation",
	ir.N: "cpu->_flag_N", ir.V: "cpu->_flag_V", ir.ZF: "cpu->_flag_Z",
	ir.C: "cpu->_flag_C", ir.I: "cpu->_flag_I", ir.DF: "cpu->_flag_D",
}

func valueName(value ir.Value) string { return fmt.Sprintf("_v%d", value.ID) }
func regName(register ir.Reg) string  { return registerField[register] }

func wramOffset(segment ir.SegRef) string {
	base := wramBase(segment)
	if segment.Index == nil {
		return base
	}
	return fmt.Sprintf("(%s + (uint32)%s)", base, regName(*segment.Index))
}

func wramBase(segment ir.SegRef) string {
	if segment.AddressParameter != nil {
		return parameterName(*segment.AddressParameter)
	}
	return fmt.Sprintf("0x%05xu", segment.Offset)
}

func addressExpression(segment ir.SegRef) (string, string, error) {
	index := ""
	if segment.Index != nil && *segment.Index == ir.X {
		index = " + cpu->X"
	} else if segment.Index != nil && *segment.Index == ir.Y {
		index = " + cpu->Y"
	}
	offset := fmt.Sprintf("0x%04x", segment.Offset)
	if segment.AddressParameter != nil {
		offset = parameterName(*segment.AddressParameter)
	}
	switch segment.Kind {
	case ir.Direct:
		// Direct-page addressing always uses bank zero. The runtime maps the
		// low WRAM mirror and hardware registers from that bank, while indexed
		// effective addresses can legitimately reach SRAM or ROM above $1FFF.
		return "0x00", fmt.Sprintf("(uint16)(cpu->D + %s%s)", offset, index), nil
	case ir.AbsoluteBank:
		if segment.Index == nil {
			return "cpu->DB", fmt.Sprintf("(uint16)(%s)", offset), nil
		}
		indexRegister := "cpu->Y"
		if *segment.Index == ir.X {
			indexRegister = "cpu->X"
		}
		effective := fmt.Sprintf("(((uint32)cpu->DB << 16) + (uint32)%s + (uint32)%s)", offset, indexRegister)
		return fmt.Sprintf("(uint8)((%s) >> 16)", effective), fmt.Sprintf("(uint16)(%s)", effective), nil
	case ir.Long:
		bank := byte(0)
		if segment.Bank != nil {
			bank = *segment.Bank
		}
		if segment.Index == nil {
			if segment.AddressParameter != nil {
				return fmt.Sprintf("(uint8)(%s >> 16)", offset), fmt.Sprintf("(uint16)%s", offset), nil
			}
			return fmt.Sprintf("0x%02x", bank), fmt.Sprintf("(uint16)(%s)", offset), nil
		}
		longAddress := fmt.Sprintf("0x%06x", uint32(bank)<<16|segment.Offset&0xffff)
		if segment.AddressParameter != nil {
			longAddress = offset
		}
		indexRegister := "cpu->Y"
		if *segment.Index == ir.X {
			indexRegister = "cpu->X"
		}
		effective := fmt.Sprintf("((uint32)%s + (uint32)%s)", longAddress, indexRegister)
		return fmt.Sprintf("(uint8)((%s) >> 16)", effective), fmt.Sprintf("(uint16)(%s)", effective), nil
	case ir.Stack:
		return "0x00", fmt.Sprintf("(uint16)(cpu->S + %s)", offset), nil
	case ir.DPIndirect:
		pointerAddress := fmt.Sprintf("(uint16)(cpu->D + 0x%04x)", segment.Offset)
		pointer := fmt.Sprintf("cpu_read16_dp(cpu, %s)", pointerAddress)
		if segment.Index == nil {
			return "cpu->DB", fmt.Sprintf("(uint16)(%s)", pointer), nil
		}
		indexRegister := "cpu->Y"
		if *segment.Index == ir.X {
			indexRegister = "cpu->X"
		}
		effective := fmt.Sprintf("(((uint32)cpu->DB << 16) + (uint32)(%s) + (uint32)%s)", pointer, indexRegister)
		return fmt.Sprintf("(uint8)((%s) >> 16)", effective), fmt.Sprintf("(uint16)(%s)", effective), nil
	case ir.DPIndirectLong:
		pointerAddress := fmt.Sprintf("(uint16)(cpu->D + 0x%04x)", segment.Offset)
		pointerLow := fmt.Sprintf("cpu_read16_dp(cpu, %s)", pointerAddress)
		pointerBank := fmt.Sprintf("cpu_read8(cpu, 0x00, (uint16)(%s + 2))", pointerAddress)
		if segment.Index == nil {
			return pointerBank, fmt.Sprintf("(uint16)(%s)", pointerLow), nil
		}
		indexRegister := "cpu->Y"
		if *segment.Index == ir.X {
			indexRegister = "cpu->X"
		}
		effective := fmt.Sprintf("(((uint32)(%s) << 16) + (uint32)(%s) + (uint32)%s)", pointerBank, pointerLow, indexRegister)
		return fmt.Sprintf("(uint8)((%s) >> 16)", effective), fmt.Sprintf("(uint16)(%s)", effective), nil
	case ir.AbsoluteIndirect:
		return "cpu->PB", fmt.Sprintf("cpu_read16(cpu, 0x00, (uint16)0x%04x)", segment.Offset), nil
	case ir.AbsoluteIndirectX:
		return "cpu->PB", fmt.Sprintf("cpu_read16(cpu, cpu->PB, (uint16)(0x%04x + cpu->X))", segment.Offset), nil
	case ir.AbsoluteIndirectLong:
		address := fmt.Sprintf("(uint16)0x%04x", segment.Offset)
		return fmt.Sprintf("cpu_read8(cpu, 0x00, (uint16)(%s + 2))", address), fmt.Sprintf("cpu_read16(cpu, 0x00, %s)", address), nil
	case ir.DPIndirectX:
		pointerAddress := fmt.Sprintf("(uint16)(cpu->D + 0x%04x + cpu->X)", segment.Offset)
		return "cpu->DB", fmt.Sprintf("cpu_read16_dp(cpu, %s)", pointerAddress), nil
	case ir.StackRelativeIndirectY:
		pointerAddress := fmt.Sprintf("(uint16)(cpu->S + 0x%04x)", segment.Offset)
		pointer := fmt.Sprintf("cpu_read16_dp(cpu, %s)", pointerAddress)
		effective := fmt.Sprintf("(((uint32)cpu->DB << 16) + (uint32)(%s) + (uint32)cpu->Y)", pointer)
		return fmt.Sprintf("(uint8)((%s) >> 16)", effective), fmt.Sprintf("(uint16)(%s)", effective), nil
	default:
		return "", "", fmt.Errorf("unsupported segment kind %q", segment.Kind)
	}
}
