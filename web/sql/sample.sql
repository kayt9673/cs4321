-- One statement per line. The lab runs each line through the SQL frontend.
-- Taste vectors are hand-written: [sweet, sour].
CREATE TABLE fruits (name TEXT, price INTEGER, taste VECTOR(2));
CREATE TABLE people (name TEXT, likes VECTOR(2));
INSERT INTO fruits VALUES ('Mango', 4, '[1,0]');
INSERT INTO fruits VALUES ('Banana', 2, '[0.9,0.1]');
INSERT INTO fruits VALUES ('Lemon', 1, '[0,1]');
INSERT INTO fruits VALUES ('Lime', 2, '[0.1,0.9]');
INSERT INTO people VALUES ('Alice', '[1,0]');
INSERT INTO people VALUES ('Bob', '[0,1]');
