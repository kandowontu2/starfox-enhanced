import hashlib
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from audit_65816_listing import audit


class ListingNativeAuditTests(unittest.TestCase):
    def setUp(self):
        self.rom = bytes(7 * 0x8000) + b"\xea"
        self.record = {"architecture": "65816", "logical_address": 0x078000,
                       "physical_address": 7 * 0x8000, "opcode": 0xea, "length": 1,
                       "opcode_matches_rom": True, "encoded_span_matches_rom": True,
                       "encoded_span_sha256": hashlib.sha256(b"\xea").hexdigest()}
        self.proof = {"complete": True, "error": None, "base_inputs_unchanged": True,
                      "forbidden_artifacts": [], "assembler_summaries": ["0 Error(s)."],
                      "counts": {"direct_instructions": 1}}
        self.generated = "    SF_END(0x078000,0xea,0x00);\n"

    def run_audit(self):
        return audit([self.record], self.proof, self.rom, self.generated)

    def test_missing_native_widths_are_guarded_candidates(self):
        report, rows = self.run_audit()
        self.assertEqual(report["verified_instruction_starts"], 1)
        self.assertEqual(report["missing_native_variants"], 3)
        self.assertFalse(report["whole_program_closure"])
        self.assertEqual(rows, ["078000 10 ea 078000 1\n", "078000 20 ea 078000 1\n",
                                "078000 30 ea 078000 1\n"])

    def test_incomplete_or_mutated_source_pass_is_rejected(self):
        for key in ("complete", "base_inputs_unchanged"):
            with self.subTest(key=key):
                self.proof[key] = False
                with self.assertRaises(ValueError):self.run_audit()
                self.proof[key] = True

    def test_instruction_span_requires_matching_hash(self):
        self.record["encoded_span_sha256"] = "0" * 64
        report, rows = self.run_audit()
        self.assertEqual(report["verified_instruction_starts"], 0)
        self.assertEqual(len(report["rejected_instructions"]), 1)
        self.assertEqual(rows, [])

    def test_nonzero_assembler_errors_are_not_success(self):
        self.proof["assembler_summaries"] = ["10 Error(s)."]
        with self.assertRaises(ValueError):self.run_audit()

    def test_scoped_direct_metadata_does_not_claim_inventory_closure(self):
        self.proof.update(complete=False, direct_instruction_metadata_complete=True,
                          assembly_complete=True, final_macro_depth=0)
        report, rows = self.run_audit()
        self.assertEqual(len(rows), 3)
        self.assertFalse(report["input_inventory_complete"])
        self.assertFalse(report["whole_program_closure"])
        self.proof["final_macro_depth"] = 1
        with self.assertRaises(ValueError):self.run_audit()

    def test_bad_mapping_and_count_fail(self):
        self.record["physical_address"] += 1
        with self.assertRaises(ValueError):self.run_audit()
        self.record["physical_address"] -= 1
        self.proof["counts"]["direct_instructions"] = 2
        with self.assertRaises(ValueError):self.run_audit()

    def test_existing_all_modes_need_no_additions(self):
        self.generated = "    SF_END(0x078000,0xea,0x00,0x10ea,0x20ea,0x30ea);\r\n"
        report, rows = self.run_audit()
        self.assertEqual(report["missing_native_variants"], 0)
        self.assertTrue(report["all_verified_native_variants_present"])
        self.assertEqual(rows, [])


    def test_opcode_opt_in_has_separate_provenance_and_no_successor_assumption(self):
        self.rom += b'\x12'
        self.record.update(length=2, encoded_span_matches_rom=False,
                           encoded_span_sha256=hashlib.sha256(b'\xea\x34').hexdigest())
        self.assertEqual(self.run_audit()[1], [])
        report, rows = audit([self.record], self.proof, self.rom, self.generated, True)
        self.assertEqual(report['verified_instruction_starts'], 0)
        self.assertEqual(report['opcode_guarded_candidate_starts'], 1)
        self.assertEqual(report['opcode_guarded_missing_native_variants'], 3)
        self.assertEqual(report['binding_provenance'][0]['kind'], 'opcode_guarded_candidate')
        self.assertTrue(report['runtime_contract']['native_only'])
        self.assertEqual(report['runtime_contract']['mx_states'], [0,16,32,48])
        self.assertFalse(report['runtime_contract']['listed_length_used_for_execution'])
        self.assertFalse(report['runtime_contract']['emulation_modes_exported'])
        self.assertTrue(all(row.split()[0] == row.split()[3] for row in rows))
        self.assertFalse(report['whole_program_closure'])

    def test_opcode_opt_in_rejects_wrong_opcode_and_missing_span_hash(self):
        self.record['opcode'] = 0xa9
        report, rows = audit([self.record], self.proof, self.rom, self.generated, True)
        self.assertFalse(rows)
        self.assertEqual(report['opcode_guarded_candidate_starts'],0)
        del self.record['encoded_span_sha256']
        with self.assertRaises(ValueError):audit([self.record],self.proof,self.rom,self.generated,True)

    def test_WRAM_needs_explicit_source_proved_physical_mapping(self):
        self.record['logical_address']=0x7f7e00
        with self.assertRaises(ValueError):self.run_audit()
        section={'id':'PATHKERN','logical_start':0x7f7e00,'logical_end':0x7f7e01,
                 'physical_start':7*0x8000,'source_proved':True,
                 'proof':{'assertions_verified':True,'source_file':'PATH/PATHKERN.ASM',
                          'source_line':38,'source_sha256':'a'*64}}
        self.proof['section_mappings']=[section]
        report,rows=self.run_audit()
        self.assertEqual(report['verified_instruction_starts'],1)
        self.assertTrue(all(row.split()[0]=='7f7e00' for row in rows))
        self.assertEqual(report['binding_provenance'][0]['mapping'],'PATHKERN')
        section['proof']['assertions_verified']=False
        with self.assertRaises(ValueError):self.run_audit()

    def test_ambiguous_or_wrong_sections_cannot_be_opcode_candidates(self):
        self.record['logical_address']=0x7f7e00
        section={'logical_start':0x7f7e00,'logical_end':0x7f7e01,'physical_start':7*0x8000,
                 'source_proved':True,'proof':{'assertions_verified':True,'source_file':'p.asm',
                 'source_line':1,'source_sha256':'a'*64}}
        self.proof['section_mappings']=[section,dict(section)]
        with self.assertRaises(ValueError):audit([self.record],self.proof,self.rom,self.generated,True)
        self.proof['section_mappings']=[section]
        self.record['physical_address']-=1
        with self.assertRaises(ValueError):audit([self.record],self.proof,self.rom,self.generated,True)

    def test_assembler_width_hint_cannot_remove_native_runtime_modes(self):
        self.record['assembler_mx']=0x20
        self.generated='    SF_END(0x008000,0xea,0x00);\n'
        report,rows=audit([self.record],self.proof,self.rom,self.generated,True)
        self.assertEqual({int(row.split()[1],16) for row in rows},{0,16,32,48})
        self.assertTrue(all(row.split()[0]==row.split()[3] for row in rows))


if __name__ == "__main__":
    unittest.main()
