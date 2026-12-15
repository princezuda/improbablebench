PRINT "Hello, world"
x = 5: y% = 7
PRINT x; y%; x + y%
PRINT 1 / 3, 2 ^ 10, 10 \ 3, 10 MOD 3
a$ = "abc" + "def"
PRINT a$, LEN(a$), UCASE$(a$), MID$(a$, 2, 3)
FOR i = 1 TO 5: PRINT i;: NEXT
PRINT
s = 0
FOR i% = 1 TO 100 STEP 2: s = s + i%: NEXT i%
PRINT "sum"; s
IF s > 100 THEN PRINT "big" ELSE PRINT "small"
DO WHILE s > 1000
  s = s - 1000
LOOP
PRINT s
PRINT RND, RND, RND
PRINT 1.401764E-02, .001, 1E-07, 1E-08
PRINT 12345678, 1234567, -3.5, 100000
PRINT 1# / 3, CINT(2.5), CINT(3.5), INT(-2.5), FIX(-2.5)
PRINT STR$(42); STR$(-1.5); VAL("  12.5xyz"); VAL("&HFF")
PRINT HEX$(255); " "; HEX$(-1); " "; OCT$(8)
