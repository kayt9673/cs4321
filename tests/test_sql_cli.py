"""Exercise the SQL CLI, JSON trace transport, and local HTTP boundary."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from urllib.error import HTTPError
from urllib.request import Request, urlopen

CLI, TRACE = sys.argv[1:3]
del sys.argv[1:3]
SERVER = Path(__file__).resolve().parents[1] / "tools" / "sql_lab.py"


class SqlCliTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="vrdb-sql-cli-")
        self.addCleanup(self.temp.cleanup)
        self.database = str(Path(self.temp.name) / "database")

    def cli(self, statement, *options):
        return subprocess.run([CLI, self.database, "sql", statement, *options],
                              capture_output=True, text=True, timeout=10)

    def trace(self, statement):
        process = subprocess.run([TRACE, self.database], input=statement,
                                 capture_output=True, text=True, timeout=10)
        result = json.loads(process.stdout)
        self.assertEqual(process.returncode, 0 if result["ok"] else 1)
        return result

    def test_reopen_csv_and_exact_integer_transport(self):
        self.assertEqual(self.cli("CREATE TABLE data (n BIGINT, t TEXT, v VECTOR(1))").returncode, 0)
        inserted = self.cli("INSERT INTO data VALUES (9223372036854775807, 'A quote: '' and a slash: \\', '[1]')")
        self.assertEqual(inserted.returncode, 0, inserted.stderr)
        response = self.trace("SELECT * FROM data")
        self.assertEqual(response["result"]["rows"][0][0], "9223372036854775807")
        self.assertEqual(response["result"]["rowIds"], ["1"])
        self.assertEqual(response["trace"]["apiCalls"], ["DatabaseManager::select(Query)"])
        control_text = "Line\nTab\tcafé"
        inserted = self.trace(f"INSERT INTO data VALUES (10, '{control_text}', '[1]')")
        self.assertEqual(inserted["trace"]["plan"], {"kind": "insert", "table": "data",
                                                     "row": ["10", control_text, [1]]})
        selected = self.cli("SELECT t FROM data WHERE n = 9223372036854775807", "--csv")
        self.assertEqual(selected.returncode, 0, selected.stderr)
        self.assertIn('"row_id","__vrdb_null_bitmap","t"', selected.stdout)
        failed = self.cli("SELECT * FROM data ORDER BY n")
        self.assertNotEqual(failed.returncode, 0)
        self.assertEqual(failed.stdout, "")
        self.assertIn("ORDER BY", failed.stderr)

    def test_trace_retains_failed_boundary(self):
        created = self.trace("CREATE TABLE data (n INT)")
        self.assertEqual(created["trace"]["plan"]["columns"][0]["type"], "INTEGER")
        parsed = self.trace("SELECT * FROM data WHERE n = 1 OR n = 2")
        self.assertFalse(parsed["ok"])
        self.assertEqual(parsed["trace"]["stage"], "translate")
        self.assertEqual(parsed["trace"]["ast"]["name"], "SELECT")
        self.assertEqual(parsed["trace"]["apiCalls"], [])
        invalid = self.trace("INSERT INTO data VALUES (1) @")
        self.assertFalse(invalid["ok"])
        self.assertEqual(invalid["trace"]["stage"], "parse")
        self.assertEqual(self.trace("SELECT * FROM data")["result"]["rows"], [])

    def test_join_projection_and_provenance(self):
        for statement in (
            "CREATE TABLE questions (id INT, topic TEXT, embedding VECTOR(2))",
            "CREATE TABLE articles (id INT, category TEXT, vector_key VECTOR(2))",
            "INSERT INTO questions VALUES (10, 'Account', '[1,0]')",
            "INSERT INTO questions VALUES (20, 'Account', NULL)",
            "INSERT INTO articles VALUES (101, 'Other', '[0,1]')",
            "INSERT INTO articles VALUES (102, 'Account', '[1,0]')",
        ):
            self.assertTrue(self.trace(statement)["ok"], statement)

        select = "SELECT articles.id, questions.id FROM questions JOIN articles ON "
        equality = select + "articles.category = questions.topic"
        response = self.trace(equality)
        joined = response["result"]
        self.assertEqual([column["name"] for column in joined["columns"]],
                         ["articles.id", "questions.id"])
        self.assertEqual(joined["rows"], [
            {"leftRowId": "1", "rightRowId": "2", "values": ["102", "10"], "distance": None},
            {"leftRowId": "2", "rightRowId": "2", "values": ["102", "20"], "distance": None},
        ])
        trace = response["trace"]
        self.assertEqual(trace["ast"]["children"][1]["children"][0]["name"], "JOIN")
        self.assertEqual(trace["plan"]["condition"]["leftColumn"], "topic")
        self.assertEqual(trace["apiCalls"], ["DatabaseManager::select(questions)",
                                             "DatabaseManager::select(articles)",
                                             "innerJoin(left, right, condition)"])

        cosine = select + "COSINE_DISTANCE(articles.vector_key, questions.embedding) <= 0"
        joined = self.trace(cosine)["result"]
        self.assertTrue(joined["hasDistance"])
        self.assertEqual(joined["rows"], [
            {"leftRowId": "1", "rightRowId": "2", "values": ["102", "10"], "distance": 0},
        ])
        selected = self.cli(cosine, "--csv")
        self.assertEqual(selected.returncode, 0, selected.stderr)
        self.assertIn('"left_row_id","right_row_id","__vrdb_null_bitmap",'
                      '"articles.id","questions.id","cosine_distance"', selected.stdout)
        for unsupported in (
            equality.replace("JOIN", "LEFT JOIN"),
            equality + " WHERE questions.id = 10",
            select + "questions.topic = questions.topic",
            select + "category = topic",
        ):
            failed = self.trace(unsupported)
            self.assertFalse(failed["ok"], unsupported)
            self.assertEqual(failed["trace"]["stage"], "translate")
            self.assertEqual(failed["trace"]["apiCalls"], [])

    def test_per_predicate_checks_match_the_result(self):
        for statement in (
            "CREATE TABLE items (n INT, label TEXT, v VECTOR(2))",
            "INSERT INTO items VALUES (1, 'a', '[1,0]')",
            "INSERT INTO items VALUES (5, 'b', '[0,1]')",
            "INSERT INTO items VALUES (9, NULL, NULL)",
        ):
            self.assertTrue(self.trace(statement)["ok"], statement)
        response = self.trace("SELECT label FROM items WHERE n >= 5 AND L2_DISTANCE(v, '[0,1]') < 0.5")
        passing = response["passingRowIds"]
        self.assertEqual(passing, [["2", "3"], ["2"]])
        both = [row_id for row_id in passing[0] if all(row_id in ids for ids in passing)]
        self.assertEqual(both, response["result"]["rowIds"])
        self.assertEqual(self.trace("DROP TABLE items")["passingRowIds"], [])

    def test_top_k_uses_nearest_neighbors(self):
        for statement in (
            "CREATE TABLE points (label TEXT, v VECTOR(2))",
            "INSERT INTO points VALUES ('a', '[1,0]')",
            "INSERT INTO points VALUES ('b', '[0,1]')",
            "INSERT INTO points VALUES ('c', '[0.9,0.1]')",
        ):
            self.assertTrue(self.trace(statement)["ok"], statement)
        top_k = "SELECT label FROM points ORDER BY L2_DISTANCE(v, '[1,0]') LIMIT 2"
        response = self.trace(top_k)
        self.assertEqual(response["trace"]["plan"]["kind"], "nearest")
        self.assertEqual(response["trace"]["apiCalls"], ["DatabaseManager::nearestNeighbors(NearestNeighborQuery)"])
        result = response["result"]
        self.assertEqual((result["kind"], result["method"], result["rowIds"], result["rows"]),
                         ("nearest", "EXACT", ["1", "3"], [["a"], ["c"]]))
        self.assertEqual(result["distances"][0], 0)
        printed = self.cli(top_k, "--csv")
        self.assertIn('"row_id","__vrdb_null_bitmap","label","distance"', printed.stdout)
        failed = self.trace("SELECT label FROM points ORDER BY L2_DISTANCE(v, '[1,0]')")
        self.assertEqual((failed["ok"], failed["trace"]["stage"]), (False, "translate"))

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
            catalog = json.load(response)
        tables = catalog["tables"]
        self.assertEqual(tables[0]["rowCount"], 1)
        self.assertEqual(tables[0]["columns"][1]["dimension"], 2)
        self.assertEqual((tables[0]["rowIds"], tables[0]["rows"]), (["1"], [["7", [1, 0]]]))
        self.assertEqual(self.trace("SELECT * FROM web_table")["result"]["rowIds"], ["1"])

        self.assertTrue(post("CREATE TABLE web_vectors (label TEXT, v VECTOR(2))")["ok"])
        self.assertTrue(post("INSERT INTO web_vectors VALUES ('same direction', '[1,0]')")["ok"])
        joined = post("SELECT web_vectors.label FROM web_table INNER JOIN web_vectors "
                      "ON COSINE_DISTANCE(web_table.v, web_vectors.v) <= 0.2")["result"]
        self.assertEqual(joined["kind"], "join")
        self.assertEqual(joined["rows"][0]["values"], ["same direction"])
        self.assertEqual(joined["rows"][0]["distance"], 0)


if __name__ == "__main__":
    unittest.main()
