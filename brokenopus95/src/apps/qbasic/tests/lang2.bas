' language coverage, second set
DECLARE SUB Counter ()
DECLARE SUB Fill (a() AS INTEGER, v AS INTEGER)
DECLARE FUNCTION Total% (a() AS INTEGER)
DEFINT A-Z
OPTION BASE 1
DIM v(5)
Fill v(), 3
PRINT "total"; Total%(v()); LBOUND(v); UBOUND(v)
Counter: Counter: Counter
' overflow is trapped
ON ERROR GOTO Trap
x% = 32767: x% = x% + 1
PRINT "x%="; x%
y& = 2147483647: y& = y& + 1
ON ERROR GOTO 0
' logic and comparisons
PRINT -1 AND 5, 0 OR 0, NOT -1, 6 EQV 3, 6 IMP 3, 7 XOR 2
PRINT 3 > 2 AND 2 > 1, "abc" < "abd", "B" > "a"
' number formatting
PRINT 1E+20, 1D+20, -0.000123, 123456.7, 1 / 7#, 2.5E-3#
PRINT 32767& + 1, 65536 * 2, 1.5 * 2, 7 / 2, 7 \ 2
PRINT CINT(-2.5), CINT(-3.5), CLNG(1E+6), CSNG(1 / 3#), CDBL(1 / 3!)
' strings
a$ = "Hello"
b$ = a$ + ", " + "World"
PRINT b$; LEN(b$); INSTR(b$, "World"); MID$(b$, 8); RIGHT$(b$, 5)
PRINT STRING$(5, "-"); SPACE$(3); "|"; LTRIM$(STR$(-7)); STR$(0)
PRINT ASC("a"); CHR$(97); HEX$(4096); OCT$(64); VAL("1E3"); VAL("-.5")
f$ = "abcdef"
MID$(f$, 3) = "XY"
PRINT f$
DIM fx AS STRING * 6
fx = "ab"
PRINT "["; fx; "]"; LEN(fx)
LSET fx = "left"
PRINT "["; fx; "]"
RSET fx = "rt"
PRINT "["; fx; "]"
' WRITE and PRINT USING
WRITE 1, "two", 3.5, -4
PRINT USING "###,###.##"; 1234567.891
PRINT USING "$###.##"; 12.345
PRINT USING "##.##-"; -1.5
PRINT USING "Item \   \ costs $$##.##"; "Widget"; 9.5
PRINT USING "_!##"; 12
' SELECT with strings and ranges
FOR i = 1 TO 4
  SELECT CASE i * 10
  CASE IS < 15: PRINT "lt15";
  CASE 20 TO 30: PRINT " 20-30";
  CASE ELSE: PRINT " else"
  END SELECT
NEXT
' nested loops with EXIT
FOR i = 1 TO 3
  FOR j = 1 TO 3
    IF j = 2 THEN EXIT FOR
    PRINT i * 10 + j;
  NEXT j
NEXT i
PRINT
k = 0
DO
  k = k + 1
  IF k MOD 2 THEN
  ELSEIF k = 4 THEN
    PRINT "four";
  ELSE
    PRINT "even";
  END IF
LOOP UNTIL k >= 6
PRINT
' FOR with negative and fractional steps
FOR s! = 1 TO 0 STEP -.25: PRINT s!;: NEXT
PRINT
' ON GOTO and computed GOSUB
FOR i = 1 TO 3
  ON i GOSUB L1, L2, L3
NEXT
PRINT
' DATA with quoted and unquoted items
RESTORE Nums
FOR i = 1 TO 4: READ d: PRINT d;: NEXT
READ w$, z$
PRINT "["; w$; "]["; z$; "]"
' SWAP strings and numbers
p$ = "first": q$ = "second": SWAP p$, q$: PRINT p$; " "; q$
m = 1: n = 2: SWAP m, n: PRINT m; n
' RND with seed
RANDOMIZE 42
r1! = RND
RANDOMIZE 42
PRINT r1! = RND
PRINT RND(0) = RND(0)
' TIMER and DATE$ shape
PRINT LEN(DATE$); MID$(DATE$, 3, 1); LEN(TIME$); MID$(TIME$, 3, 1)
' memory emulation
DEF SEG = &HB800
POKE 0, 65: POKE 1, 30
PRINT SCREEN(1, 1); PEEK(0); PEEK(1)
DEF SEG
DIM arr(10) AS INTEGER
arr(3) = 258
DEF SEG = VARSEG(arr(1))
PRINT PEEK(VARPTR(arr(3))); PEEK(VARPTR(arr(3)) + 1)
DEF SEG
PRINT FRE("") > 0
PRINT "done"
END

Trap:
PRINT "trapped"; ERR
RESUME NEXT

L1: PRINT "one";: RETURN
L2: PRINT " two";: RETURN
L3: PRINT " three";: RETURN

Nums:
DATA 1, 2.5, -3, &H10
DATA "  padded  ", unquoted text

SUB Counter
  STATIC n
  n = n + 1
  PRINT "count"; n
END SUB

SUB Fill (a() AS INTEGER, v AS INTEGER)
  FOR i = LBOUND(a) TO UBOUND(a): a(i) = v * i: NEXT
END SUB

FUNCTION Total% (a() AS INTEGER)
  t = 0
  FOR i = LBOUND(a) TO UBOUND(a): t = t + a(i): NEXT
  Total% = t
END FUNCTION
