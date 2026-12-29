"""Synthetic regression copied from the confirmed ARGSFXX probe format only."""
import importlib.util
import hashlib
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("listing", ROOT / "tools/export_argsfx_listing.py")
listing = importlib.util.module_from_spec(SPEC);SPEC.loader.exec_module(listing)
SOURCE = "cpair macro\n list on\n nop\n nop\n endm\ngcache macro\n list on\n db $02\n endm\n"
APPROVED = [{"name": "gcache", "architecture": "gsu", "opcode": 2,
             "definition_sha256": hashlib.sha256(b"gcache macro\nlist on\ndb $02\nendm\n").hexdigest()}]
ROWS = [
    (0x8000, "", "org $008000,0"), (0x8000, "", "longa"), (0x8000, "", "longi"),
    (0x8000, "EA", "nop"), (0x8001, "A93412", "lda #$1234"),
    (0x8007, "", "db $ea,$a9,$7f"), (0x8007, "", "cpair macro"),
    (0x8007, "", "list on"), (0x8007, "", "nop"), (0x8007, "", "nop"),
    (0x8007, "", "endm"), (0x8007, "", "cpair"), (0x8009, "", "shorta"),
    (0x8009, "A956", "lda #$56"), (0x800b, "", "mario on"),
    (0x18000, "", "org $018000,$20"), (0x18000, "01", "nop"), (0x18001, "4C", "plot"),
    (0x18002, "", "gcache macro"), (0x18002, "", "list on"), (0x18002, "", "db $02"),
    (0x18002, "", "endm"), (0x18002, "", "gcache"), (0x18006, "", "db $01,$4c,$00"),
    (0x18006, "", "mario off"), (0x8020, "", "org $008020,$40"),
    (0x8020, "EA", "nop"), (0x8022, "", "db $ea"), (0x8022, "EA", "nop")]


def text(rows):return "".join(f"\t{pc:08X}\t{encoded}\t\t{source}\r\r\n" for pc, encoded, source in rows)


class ListingTests(unittest.TestCase):
    def test_confirmed_ten_instructions_and_data(self):
        result = listing.export_listing(text(ROWS), [SOURCE], APPROVED);instructions = result["instructions"]
        self.assertEqual(result["gaps"], [])
        self.assertEqual([(r["logical_address"], r["physical_address"], r["opcode"]) for r in instructions],
            [(0x8000, 0, 0xea), (0x8001, 1, 0xa9), (0x8007, 7, 0xea), (0x8008, 8, 0xea),
             (0x8009, 9, 0xa9), (0x18000, 0x20, 1), (0x18001, 0x21, 0x4c),
             (0x18002, 0x22, 2), (0x8020, 0x40, 0xea), (0x8022, 0x42, 0xea)])
        self.assertEqual([r["architecture"] for r in instructions], ["65816"] * 5 + ["gsu"] * 3 + ["65816"] * 2)
        self.assertTrue(all(r["source_location"] is None for r in instructions))
        self.assertEqual([(r["logical_start"], r["logical_end"]) for r in result["data_ranges"]],
                         [(0x8004, 0x8007), (0x18003, 0x18006), (0x8021, 0x8022)])

    def test_mixed_macro_rejected_not_swallowed_as_code(self):
        mixed = SOURCE.replace(" nop\n nop", " nop\n db $ea")
        result = listing.export_listing(text(ROWS), [mixed], APPROVED)
        self.assertEqual(len(result["instructions"]), 8)
        self.assertTrue(any(g["reason"] == "unsupported_macro" and g["macro"] == "cpair" for g in result["gaps"]))
        self.assertFalse(any(r["logical_address"] in {0x18003, 0x18004, 0x18005} for r in result["instructions"]))

    def test_macro_definitions_do_not_change_architecture_or_emit(self):
        rows = [(0x8000, "", "org $8000,0"), (0x8000, "", "mixed macro"),
                (0x8000, "", "mario on"), (0x8000, "EA", "nop"),
                (0x8000, "", "endm"), (0x8000, "EA", "nop")]
        result = listing.export_listing(text(rows), ["mixed macro\n mario on\n nop\n endm"])
        self.assertEqual(len(result["instructions"]), 1)
        self.assertEqual(result["instructions"][0]["architecture"], "65816")

    def test_symbolic_org_is_an_explicit_gap(self):
        result = listing.export_listing(text([(0x8000, "", "org base,0"), (0x8000, "EA", "nop")]), [])
        self.assertFalse(result["instructions"])
        self.assertTrue(any(g["reason"] == "unsupported_org" for g in result["gaps"]))

    def test_renamed_nop_body_and_invocation_architecture(self):
        renamed = SOURCE.replace("cpair", "other_pair")
        rows = [(pc, encoded, source.replace("cpair", "other_pair")) for pc, encoded, source in ROWS]
        result = listing.export_listing(text(rows), [renamed], APPROVED)
        self.assertEqual(len(result["instructions"]), 10)
        self.assertFalse(result["gaps"])
        gsu = [(0, "", "mario on"), (0x18000, "", "org $18000,0"), (0x18000, "", "other_pair")]
        result = listing.export_listing(text(gsu), [renamed])
        self.assertEqual([r["opcode"] for r in result["instructions"]], [1, 1])

    def test_db_bytes_need_name_hash_architecture_and_opcode_approval(self):
        invalid = [[], [{**APPROVED[0], "name": "some_other_name"}],
                   [{**APPROVED[0], "definition_sha256": "0" * 64}],
                   [{**APPROVED[0], "architecture": "65816"}], [{**APPROVED[0], "opcode": 1}]]
        for approvals in invalid:
            result = listing.export_listing(text(ROWS), [SOURCE], approvals)
            self.assertEqual(len(result["instructions"]), 9)
            self.assertTrue(any(g["reason"] == "unsupported_macro" and g["macro"] == "gcache" for g in result["gaps"]))
        rows = [(0, "", "mario on"), (0x18000, "", "org $18000,0"), (0x18000, "", "data_only")]
        result = listing.export_listing(text(rows), [SOURCE + "data_only macro\n db $02\n endm\n"], APPROVED)
        self.assertFalse(result["instructions"])
        self.assertTrue(any(g["reason"] == "unsupported_macro" for g in result["gaps"]))

    def test_fixed_rep_sep_bodies_use_provided_equates(self):
        source = """p_a equ 00100000b
p_x equ 00010000b
make_small macro
 shorta
 sep #p_a
 endm
make_wide macro
 longa
 longi
 rep #p_a+p_x
 endm
mixed_width macro
 shorta
 longi
 sep #p_a
 rep #p_x
 endm
"""
        rows = [(0x8000, "", "org $8000,$10"), (0x8000, "", "make_small"),
                (0x8002, "", "make_wide"), (0x8004, "", "mixed_width"), (0x8008, "EA", "nop")]
        result = listing.export_listing(text(rows), [source])
        self.assertFalse(result["gaps"])
        self.assertEqual([(r["logical_address"], r["opcode"], r["length"]) for r in result["instructions"]],
                         [(0x8000, 0xe2, 2), (0x8002, 0xc2, 2), (0x8004, 0xe2, 2), (0x8006, 0xc2, 2), (0x8008, 0xea, 1)])
        result = listing.export_listing(text(rows), [source.replace("p_a equ 00100000b\n", "")])
        self.assertTrue(any(g["reason"] == "unsupported_macro" for g in result["gaps"]))


    def test_adjacent_named_macro_declaration_echo_does_not_swallow_code(self):
        rows = [(0, "", "named macro [name,base]"), (0, "", "named macro [name,base]"),
                (0, "", "nop"), (0, "", "endm"), (0x8000, "", "org $8000,0"),
                (0x8000, "EA", "nop"), (0x8002, "", "db $ea")]
        result = listing.export_listing(text(rows), [])
        self.assertEqual([(r['logical_address'],r['opcode']) for r in result['instructions']], [(0x8000,0xea)])
        self.assertEqual(result['instructions'][0]['encoded_span_sha256'], '3ad4e44a4306fb62b2df0ab7069c67b9a0f8c8eff9f1cba8e7f851199df720c9')
        self.assertFalse(result['gaps'])
        state=listing.MacroDefinitionState()
        for pc,encoded,source in rows:state.consume(pc,encoded,source)
        self.assertEqual(state.duplicate_echoes,1)
        self.assertFalse(state.stack)

    def test_different_nested_macro_declarations_fail_closed(self):
        rows = [(0, "", "outer macro"), (0, "", "inner macro"), (0, "", "endm"), (0, "", "endm")]
        result = listing.export_listing(text(rows), [])
        self.assertFalse(result['instructions'])
        self.assertTrue(any(g['reason']=='unsupported_nested_macro_definition' for g in result['gaps']))


if __name__ == "__main__":unittest.main()
