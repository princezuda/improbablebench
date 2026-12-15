DECLARE SUB Swapper (a AS INTEGER, b AS INTEGER)
DECLARE FUNCTION Fact& (n AS INTEGER)
DECLARE FUNCTION Greet$ (n$)
DEFINT A-Z
TYPE PointT
  x AS INTEGER
  y AS INTEGER
  label AS STRING * 5
END TYPE
CONST PI = 3.14159, MAXN = 10
DIM SHARED total AS LONG
DIM p AS PointT, pts(1 TO 3) AS PointT
p.x = 3: p.y = 4: p.label = "home"
PRINT p.x; p.y; "["; p.label; "]"
FOR i = 1 TO 3
  pts(i).x = i * 10: pts(i).y = i * i
NEXT
PRINT pts(2).x; pts(3).y
a = 1: b = 2
Swapper a, b
PRINT a; b
CALL Swapper(a, (b))
PRINT a; b
PRINT Fact&(10)
PRINT Greet$("Ada")
DIM m(MAXN, 2)
FOR i = 0 TO MAXN: m(i, 1) = i * 2: NEXT
PRINT m(7, 1); UBOUND(m); UBOUND(m, 2); LBOUND(m)
total = 0
AddUp 5
AddUp 7
PRINT "total"; total
SELECT CASE total
CASE 1 TO 10: PRINT "small"
CASE 12, 13: PRINT "twelve or thirteen"
CASE IS > 100: PRINT "huge"
CASE ELSE: PRINT "other"
END SELECT
k$ = "b"
SELECT CASE k$
CASE "a": PRINT "A!"
CASE "b", "c": PRINT "B or C"
END SELECT
GOSUB 1000
PRINT "back"
ON 2 GOSUB 2000, 3000
n = 0
10 n = n + 1
IF n < 3 THEN GOTO 10
PRINT "n="; n
WHILE n > 0: n = n - 1: WEND
PRINT "n="; n
DO
  n = n + 1
  IF n = 4 THEN EXIT DO
LOOP UNTIL n > 10
PRINT "n="; n
RESTORE 500
READ q$, r, s!
PRINT q$; r; s!
500 DATA "hello, world", 42, 3.5
DEF FNsq (x) = x * x
PRINT FNsq(9)
REDIM d(5) AS STRING
d(5) = "five"
PRINT d(5); UBOUND(d)
REDIM d(2 TO 7) AS STRING
PRINT LBOUND(d); UBOUND(d); "["; d(5); "]"
PRINT PI * 2
END

1000 PRINT "in gosub"
RETURN
2000 PRINT "two": RETURN
3000 PRINT "three": RETURN

SUB AddUp (v)
  STATIC ncalls
  ncalls = ncalls + 1
  total = total + v
  PRINT "call"; ncalls
END SUB

FUNCTION Fact& (n AS INTEGER)
  IF n <= 1 THEN Fact& = 1 ELSE Fact& = n * Fact&(n - 1)
END FUNCTION

FUNCTION Greet$ (n$)
  Greet$ = "Hello, " + n$ + "!"
END FUNCTION

SUB Swapper (a AS INTEGER, b AS INTEGER)
  SWAP a, b
END SUB
