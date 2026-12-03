"""Exercise the SQL frontend through `vrdb_cli <database> sql`."""

import csv
import io
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

CLI = sys.argv.pop(1)


class SqlCliTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="vrdb-sql-cli-")
        self.addCleanup(self.temp.cleanup)
        self.database = str(Path(self.temp.name) / "database")

    def cli(self, statement, *options):
        return subprocess.run([CLI, self.database, "sql", statement, *options],
                              capture_output=True, text=True, timeout=10)

    def run_all(self, *statements):
        for statement in statements:
            result = self.cli(statement)
            self.assertEqual(result.returncode, 0, f"{statement}: {result.stderr}")

    def csv_rows(self, statement):
        result = self.cli(statement, "--csv")
        self.assertEqual(result.returncode, 0, result.stderr)
        return list(csv.reader(io.StringIO(result.stdout)))

    def assert_rejected(self, statement, message):
        result = self.cli(statement)
        self.assertNotEqual(result.returncode, 0, statement)
        self.assertEqual(result.stdout, "")
        self.assertIn(message, result.stderr)

    def test_reopen_csv_and_exact_values(self):
        self.run_all("CREATE TABLE data (n BIGINT, t TEXT, v VECTOR(1))",
                     "INSERT INTO data VALUES (9223372036854775807, 'A quote: '' and a slash: \\', '[1]')",
                     "INSERT INTO data VALUES (10, 'Line\nTab\tcafé', '[1]')")
        rows = self.csv_rows("SELECT * FROM data")
        self.assertEqual(rows[0], ["row_id", "__vrdb_null_bitmap", "n", "t", "v"])
        self.assertEqual(rows[1], ["1", "000", "9223372036854775807", "A quote: ' and a slash: \\", "[1]"])
        self.assertEqual(rows[2][3], "Line\nTab\tcafé")
        self.assertEqual(self.csv_rows("SELECT t FROM data WHERE n = 10")[1][2], "Line\nTab\tcafé")
        self.assert_rejected("SELECT * FROM data ORDER BY n", "ORDER BY")
        self.assert_rejected("SELECT * FROM data WHERE n = 1 OR n = 2", "OR")
        self.assert_rejected("INSERT INTO data VALUES (1) @", "syntax error")

    def test_join_projection_and_row_ids(self):
        self.run_all("CREATE TABLE questions (id INT, topic TEXT, embedding VECTOR(2))",
                     "CREATE TABLE articles (id INT, category TEXT, vector_key VECTOR(2))",
                     "INSERT INTO questions VALUES (10, 'Account', '[1,0]')",
                     "INSERT INTO questions VALUES (20, 'Account', NULL)",
                     "INSERT INTO articles VALUES (101, 'Other', '[0,1]')",
                     "INSERT INTO articles VALUES (102, 'Account', '[1,0]')")
        select = "SELECT articles.id, questions.id FROM questions JOIN articles ON "
        equality = select + "articles.category = questions.topic"
        self.assertEqual(self.csv_rows(equality), [
            ["left_row_id", "right_row_id", "__vrdb_null_bitmap", "articles.id", "questions.id"],
            ["1", "2", "00", "102", "10"],
            ["2", "2", "00", "102", "20"],
        ])
        cosine = select + "COSINE_DISTANCE(articles.vector_key, questions.embedding) <= 0"
        self.assertEqual(self.csv_rows(cosine), [
            ["left_row_id", "right_row_id", "__vrdb_null_bitmap", "articles.id", "questions.id",
             "cosine_distance"],
            ["1", "2", "00", "102", "10", "0"],
        ])
        for unsupported in (equality.replace("JOIN", "LEFT JOIN"),
                            equality + " WHERE questions.id = 10",
                            select + "questions.topic = questions.topic",
                            select + "category = topic"):
            self.assertNotEqual(self.cli(unsupported).returncode, 0, unsupported)

    def test_top_k_uses_nearest_neighbors(self):
        self.run_all("CREATE TABLE points (label TEXT, v VECTOR(2))",
                     "INSERT INTO points VALUES ('a', '[1,0]')",
                     "INSERT INTO points VALUES ('b', '[0,1]')",
                     "INSERT INTO points VALUES ('c', '[0.9,0.1]')")
        rows = self.csv_rows("SELECT label FROM points ORDER BY L2_DISTANCE(v, '[1,0]') LIMIT 2")
        self.assertEqual(rows[0], ["row_id", "__vrdb_null_bitmap", "label", "distance"])
        self.assertEqual([row[:3] for row in rows[1:]], [["1", "0", "a"], ["3", "0", "c"]])
        self.assertEqual(float(rows[1][3]), 0)
        self.assertAlmostEqual(float(rows[2][3]), 0.02 ** 0.5)
        self.assert_rejected("SELECT label FROM points ORDER BY L2_DISTANCE(v, '[1,0]')", "LIMIT")
        self.assert_rejected("SELECT COUNT(*) FROM points", "COUNT")


if __name__ == "__main__":
    unittest.main()
