#!/usr/bin/env python3
"""Unit checks for crlive.fuse_branches (compare -> branch fusion across straight-line instructions)."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import crlive


def writer(mask=4, field=0, a="(int32_t)r12", b="0"):
    return (0x100, 0x2C000000, "cr_set_s_m(c, %d, %s, %s, %d);" % (field, a, b, mask))


def branch(bit=2, bo=0x14, lk=0):
    w = (16 << 26) | (bo << 21) | (bit << 16) | 0x10 | lk
    return (0x108, w, "if (c->cr[%d]) { goto L_200; }" % bit)


class FuseTests(unittest.TestCase):
    def fused(self, insns, labels=(), verify=False):
        out = crlive.fuse_branches(insns, [0] * len(insns), [None] * len(insns),
                                   labels=labels, verify=verify)
        return out

    def test_adjacent(self):
        self.assertEqual(self.fused([writer(), branch()])[0][2], ";")

    def test_cross_safe_instruction(self):
        insns = [writer(), (0x104, 0x3BE00000, "r31 = 0u + 0x10470000u;"), branch()]
        self.assertEqual(self.fused(insns)[0][2], ";")

    def test_operand_write_blocks(self):
        insns = [writer(), (0x104, 0x398C0001, "r12 = r12 + 1u;"), branch()]
        self.assertEqual(self.fused(insns)[0][2], insns[0][2])

    def test_cr_write_blocks(self):
        insns = [writer(), (0x104, 0x2C000000, "cr_set_s_m(c, 0, (int32_t)r5, 0, 4);"), branch()]
        self.assertEqual(self.fused(insns)[0][2], insns[0][2])

    def test_control_flow_blocks(self):
        insns = [writer(), (0x104, 0x48000010, "goto L_200;"), branch()]
        self.assertEqual(self.fused(insns)[0][2], insns[0][2])

    def test_branch_label_blocks(self):
        insns = [writer(), branch()]
        self.assertEqual(self.fused(insns, labels=(0x108,))[0][2], insns[0][2])

    def test_middle_label_blocks(self):
        insns = [writer(), (0x104, 0x3BE00000, "r31 = 0u + 0x10470000u;"), branch()]
        self.assertEqual(self.fused(insns, labels=(0x104,))[0][2], insns[0][2])

    def test_ctr_branch_declined(self):
        insns = [writer(), (0x108, 0x42000010, "c->ctr--; if (c->ctr != 0 && c->cr[2]) { goto L_200; }")]
        self.assertEqual(self.fused(insns)[0][2], insns[0][2])

    def test_verify_keeps_store(self):
        insns = [writer(), (0x104, 0x3BE00000, "r31 = 0u + 0x10470000u;"), branch()]
        out = self.fused(insns, verify=True)
        self.assertTrue(out[0][2].startswith("cr_set_s_m"))
        self.assertTrue(any("ppc_cr_agree" in s for _, _, s in out))


if __name__ == "__main__":
    unittest.main()
