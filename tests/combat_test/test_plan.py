"""Offline planning checks. No SDK, display, save access or network connection."""
import unittest
from plan import build, catalog, SCENARIOS, GROUPS, line

class PlanTests(unittest.TestCase):
    def test_coverage_and_origin_parity(self):
        roster,_=catalog()
        cases=build("20261215T010000Z", roster)
        self.assertEqual(len(cases),len(roster)*len(SCENARIOS)*len(GROUPS)*2)
        self.assertEqual(len({q["key"] for q in cases}),len(cases))
        for host,client in zip(cases[::2],cases[1::2]):
            self.assertEqual(host["key"],client["baseline_key"])
            self.assertEqual(host["evidence"],"telemetry")
            self.assertEqual(host["duration_ms"],20000)
            self.assertEqual({**host,"key":client["key"],"origin":"client"},client)
            if host["blocked"]:
                with self.assertRaises(ValueError):line(client)
                continue
            h,c=(line(q).rstrip("\n").split("\t") for q in (host,client))
            self.assertEqual((h[3],c[3]),("host","client"))
            self.assertEqual(h[1:3]+h[4:],c[1:3]+c[4:])
            self.assertEqual(len(h),48)
            self.assertLessEqual(len(client["key"]),78)
            if host["group"]=="mixed":
                self.assertEqual(host["primary"]["map_key"],host["secondary"]["map_key"])
    def test_designated_stock_pair(self):
        result=build("TEST",["1280"],["mixed"],["mixed"])
        self.assertFalse(result[0]["blocked"])
        self.assertEqual(result[0]["secondary"]["mob"],"1282")
        self.assertEqual(result[0]["level"],23)
    def test_refuse_unknown_inputs(self):
        for mobs in [["made-up"],["../unknown"]]:
            with self.assertRaises(ValueError):build("TEST",mobs)
        with self.assertRaises(ValueError):build("TEST",["1280"],duration_ms=0)
        with self.assertRaises(ValueError):build("../",["1280"])

if __name__=="__main__":
    unittest.main()
