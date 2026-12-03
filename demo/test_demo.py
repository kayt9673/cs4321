"""Exercise the demo's JSON trace tool and its local HTTP server."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from urllib.error import HTTPError
from urllib.request import Request, urlopen

TRACE = sys.argv.pop(1)
SERVER = Path(__file__).resolve().parent / "sql_lab.py"


class DemoTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="vrdb-demo-")
        self.addCleanup(self.temp.cleanup)
        self.database = str(Path(self.temp.name) / "database")

    def trace(self, statement):
        process = subprocess.run([TRACE, self.database], input=statement,
                                 capture_output=True, text=True, timeout=10)
        result = json.loads(process.stdout)
        self.assertEqual(process.returncode, 0 if result["ok"] else 1)
        return result

    def run_all(self, *statements):
        for statement in statements:
            self.assertTrue(self.trace(statement)["ok"], statement)

    def test_trace_reports_each_stage(self):
        created = self.trace("CREATE TABLE data (n INT, v VECTOR(2))")
        self.assertEqual(created["trace"]["stage"], "complete")
        self.assertEqual(created["trace"]["plan"]["columns"][1]["type"], "VECTOR")
        vector_type = created["trace"]["ast"]["children"][1]["children"][0]
        self.assertEqual((vector_type["detail"], vector_type["extension"]), ("VECTOR(2)", True))
        inserted = self.trace("INSERT INTO data VALUES (9223372036854775807, '[1,0]')")
        self.assertEqual(inserted["trace"]["plan"]["row"], ["9223372036854775807", [1, 0]])
        rejected = self.trace("SELECT * FROM data WHERE n = 1 OR n = 2")
        self.assertEqual((rejected["ok"], rejected["trace"]["stage"]), (False, "translate"))
        self.assertEqual(rejected["trace"]["ast"]["name"], "SELECT")
        invalid = self.trace("INSERT INTO data VALUES (1) @")
        self.assertEqual((invalid["ok"], invalid["trace"]["stage"]), (False, "parse"))
        self.assertIn("syntax error", invalid["error"])

    def test_per_predicate_checks_match_the_result(self):
        self.run_all("CREATE TABLE items (n INT, label TEXT, v VECTOR(2))",
                     "INSERT INTO items VALUES (1, 'a', '[1,0]')",
                     "INSERT INTO items VALUES (5, 'b', '[0,1]')",
                     "INSERT INTO items VALUES (9, NULL, NULL)")
        response = self.trace("SELECT label FROM items WHERE n >= 5 AND L2_DISTANCE(v, '[0,1]') < 0.5")
        passing = response["passingRowIds"]
        self.assertEqual(passing, [["2", "3"], ["2"]])
        both = [row_id for row_id in passing[0] if all(row_id in ids for ids in passing)]
        self.assertEqual(both, response["result"]["rowIds"])
        self.assertEqual(self.trace("DROP TABLE items")["passingRowIds"], [])

    def test_top_k_and_join_plans(self):
        self.run_all("CREATE TABLE points (label TEXT, v VECTOR(2))",
                     "CREATE TABLE people (name TEXT, likes VECTOR(2))",
                     "INSERT INTO points VALUES ('a', '[1,0]')",
                     "INSERT INTO points VALUES ('c', '[0.9,0.1]')",
                     "INSERT INTO people VALUES ('Alice', '[1,0]')")
        nearest = self.trace("SELECT label FROM points ORDER BY L2_DISTANCE(v, '[1,0]') LIMIT 2")
        self.assertEqual(nearest["trace"]["plan"]["kind"], "nearest")
        result = nearest["result"]
        self.assertEqual((result["kind"], result["method"], result["rows"]), ("nearest", "EXACT", [["a"], ["c"]]))
        joined = self.trace("SELECT people.name, points.label FROM people JOIN points "
                            "ON COSINE_DISTANCE(people.likes, points.v) <= 0.1")
        self.assertEqual(joined["trace"]["plan"]["condition"]["kind"], "CosineWithin")
        self.assertEqual([row["values"] for row in joined["result"]["rows"]], [["Alice", "a"], ["Alice", "c"]])

    def test_http_executes_the_same_database(self):
        server = subprocess.Popen([sys.executable, str(SERVER), "--trace", TRACE,
                                   "--database", self.database, "--port", "0"],
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.addCleanup(server.stderr.close)
        self.addCleanup(server.stdout.close)

        def stop():
            server.terminate()
            server.wait(timeout=5)
        self.addCleanup(stop)
        url = server.stdout.readline().strip().removeprefix("Demo: ")
        self.assertTrue(url.startswith("http://127.0.0.1:"))
        with urlopen(url, timeout=5) as response:
            self.assertIn(b"Vector-Relational Database Demo", response.read())

        def post(statement, origin=None):
            headers = {"Content-Type": "application/json"}
            if origin:
                headers["Origin"] = origin
            request = Request(url + "/api/execute", json.dumps({"sql": statement}).encode(), headers)
            with urlopen(request, timeout=10) as response:
                return json.load(response)

        self.assertTrue(post("CREATE TABLE web_table (n INT, v VECTOR(2))")["ok"])
        self.assertTrue(post("INSERT INTO web_table VALUES (7, '[1,0]')")["ok"])
        self.assertEqual(post("SELECT * FROM web_table")["result"]["rows"], [["7", [1, 0]]])
        self.assertFalse(post("SELECT * FROM web_table ORDER BY n")["ok"])
        with self.assertRaises(HTTPError) as rejected:
            post("DROP TABLE web_table", "https://example.invalid")
        self.assertEqual(rejected.exception.code, 403)
        with urlopen(url + "/api/catalog", timeout=5) as response:
            tables = json.load(response)["tables"]
        self.assertEqual((tables[0]["rowCount"], tables[0]["rows"]), (1, [["7", [1, 0]]]))
        with urlopen(url + "/sample.sql", timeout=5) as response:
            self.assertIn(b"CREATE TABLE fruits", response.read())


if __name__ == "__main__":
    unittest.main()
