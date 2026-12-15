ON ERROR GOTO Handler
x = 1 / 0
PRINT "after div"
DIM a(5)
a(9) = 1
PRINT "after subscript"
ERROR 57
PRINT "after error 57"
ON ERROR GOTO 0
PRINT USING "###.##"; 3.14159; -2.5
PRINT USING "Total: $$#,###.##"; 1234.5
PRINT USING "**####"; 42
PRINT USING "+##.#"; 5; -5
PRINT USING "##.##^^^^"; 12345
PRINT USING "!"; "xyz"
PRINT USING "\  \|"; "abcdefgh"
PRINT USING "& is &"; "sky"; "blue"
PRINT USING "##"; 123
INPUT "Name"; n$
INPUT "Two numbers", p, q
PRINT n$; p + q
LINE INPUT "Line: "; l$
PRINT "["; l$; "]"
OPEN "qbtest.txt" FOR OUTPUT AS #1
PRINT #1, "first line"
WRITE #1, "quoted", 42, 3.5
PRINT #1, 1; 2; 3
CLOSE #1
OPEN "qbtest.txt" FOR INPUT AS #2
LINE INPUT #2, t$
INPUT #2, a$, b%, c!
INPUT #2, d, e, f
PRINT t$; "|"; a$; "|"; b%; c!; d; e; f; EOF(2)
CLOSE
OPEN "qbtest.txt" FOR APPEND AS #1
PRINT #1, "appended"
CLOSE #1
OPEN "qbtest.txt" FOR INPUT AS #1
DO UNTIL EOF(1)
  LINE INPUT #1, t$
  cnt = cnt + 1
LOOP
CLOSE #1
PRINT "lines"; cnt
TYPE Rec
  id AS INTEGER
  nm AS STRING * 8
  v AS DOUBLE
END TYPE
DIM r AS Rec
OPEN "qbtest.dat" FOR RANDOM AS #1 LEN = LEN(r)
FOR i = 1 TO 3
  r.id = i: r.nm = "item" + LTRIM$(STR$(i)): r.v = i * 1.5
  PUT #1, i, r
NEXT
GET #1, 2, r
PRINT r.id; r.nm; r.v; LOF(1); LOC(1)
CLOSE #1
KILL "qbtest.txt"
KILL "qbtest.dat"
PRINT INSTR("hello world", "o"); INSTR(6, "hello world", "o"); INSTR("abc", "")
PRINT LEFT$("hello", 2); RIGHT$("hello", 3); SPACE$(2); STRING$(3, "*"); STRING$(2, 65)
PRINT LTRIM$("  x  "); "|"; RTRIM$("  x  "); "|"; LCASE$("ABC"); ASC("A"); CHR$(66)
s$ = "hello": MID$(s$, 2, 3) = "EYY": PRINT s$
PRINT CVI(MKI$(12345)); CVL(MKL$(-99999)); CVS(MKS$(1.5)); CVD(MKD$(2.25))
PRINT CVSMBF(MKSMBF$(3.75)); CVDMBF(MKDMBF$(-0.125))
PRINT SGN(-3); ABS(-7); SQR(16); EXP(0); LOG(1); ATN(1) * 4
PRINT 7 \ 2; -7 \ 2; -7 MOD 3; 2 ^ -1; NOT 0; 5 AND 3; 5 OR 3; 5 XOR 3
PRINT 5 > 3; "a" < "b"; 1 = 2
END

Handler:
PRINT "Error"; ERR; "at line"; ERL
RESUME NEXT
