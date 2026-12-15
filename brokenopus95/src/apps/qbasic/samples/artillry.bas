' ARTILLRY.BAS - Rooftop Robots, an artillery duel for two players
'
' Two robots stand on the roofs of a night-time skyline and take turns
' lobbing spinning bananas at each other. Type an angle (0-90 degrees) and a
' speed (1-200). Gravity pulls, the wind pushes, and buildings crumble.
' First robot to three hits wins.

DEFINT A-Z
DECLARE SUB MakeSkyline ()
DECLARE SUB DrawRobot (x, y, arm)
DECLARE SUB DrawMoon ()
DECLARE SUB DrawWind ()
DECLARE SUB Explode (x, y, r)
DECLARE SUB Scores ()
DECLARE FUNCTION Throw (who, angle!, speed!)
DECLARE SUB MakeBananas ()

CONST SKY = 1, WINDOWLIT = 14, WINDOWDARK = 8, ROBOT = 7, BANANACOL = 14
CONST GRAVITY = 9.8

DIM SHARED bx(1 TO 40), bw(1 TO 40), bh(1 TO 40), nb
DIM SHARED rx(1 TO 2), ry(1 TO 2), wins(1 TO 2)
DIM SHARED wind!
DIM SHARED ban(0 TO 3, 0 TO 40)
DIM SHARED names$(1 TO 2)

RANDOMIZE TIMER
SCREEN 12
names$(1) = "Robot Red": names$(2) = "Robot Blue"
MakeBananas
who = 1
DO
  MakeSkyline
  DO
    Scores
    LOCATE 1, 1
    COLOR 15
    IF who = 1 THEN LOCATE 1, 2 ELSE LOCATE 1, 60
    PRINT names$(who)
    IF who = 1 THEN LOCATE 2, 2 ELSE LOCATE 2, 60
    INPUT "Angle "; a!
    IF who = 1 THEN LOCATE 3, 2 ELSE LOCATE 3, 60
    INPUT "Speed "; v!
    IF a! < 0 THEN a! = 0
    IF a! > 90 THEN a! = 90
    IF v! < 1 THEN v! = 1
    IF v! > 200 THEN v! = 200
    ' clear the input area
    LINE (0, 0)-(639, 50), SKY, BF
    DrawMoon
    hit = Throw(who, a!, v!)
    IF hit THEN
      Scores
      PLAY "MF T200 O4 L16 C E G >C8 <G16 >C4"
      SLEEP 2
      EXIT DO
    END IF
    who = 3 - who
  LOOP
LOOP UNTIL wins(1) = 3 OR wins(2) = 3
CLS
COLOR 14
LOCATE 12, 30
IF wins(1) = 3 THEN PRINT names$(1); " wins!" ELSE PRINT names$(2); " wins!"
LOCATE 14, 30: PRINT "Press any key"
DO: LOOP WHILE INKEY$ = ""
SCREEN 0
WIDTH 80
END

SUB DrawMoon
  CIRCLE (320, 70), 22, 15
  PAINT (320, 70), 15, 15
  CIRCLE (312, 64), 5, 7
  CIRCLE (329, 77), 3, 7
  CIRCLE (322, 60), 2, 7
END SUB

SUB DrawRobot (x, y, arm)
  ' feet on (x, y): treads, body, head with an antenna and one throwing arm
  LINE (x - 9, y - 4)-(x + 9, y), 8, BF
  LINE (x - 7, y - 20)-(x + 7, y - 5), ROBOT, BF
  LINE (x - 5, y - 17)-(x + 5, y - 9), 9, B
  LINE (x - 5, y - 30)-(x + 5, y - 21), ROBOT, BF
  PSET (x - 2, y - 26), 12: PSET (x + 2, y - 26), 12
  LINE (x, y - 30)-(x, y - 35), ROBOT
  CIRCLE (x, y - 36), 1, 12
  IF arm = 1 THEN
    LINE (x - 7, y - 18)-(x - 13, y - 28), ROBOT
  ELSEIF arm = 2 THEN
    LINE (x + 7, y - 18)-(x + 13, y - 28), ROBOT
  END IF
  LINE (x - 7, y - 18)-(x - 12, y - 10), ROBOT
  LINE (x + 7, y - 18)-(x + 12, y - 10), ROBOT
END SUB

SUB DrawWind
  y = 470
  LINE (270, y - 6)-(370, y + 6), SKY, BF
  IF wind! = 0 THEN EXIT SUB
  length = wind! * 5
  LINE (320, y)-(320 + length, y), 12
  IF length > 0 THEN
    LINE (320 + length, y)-(320 + length - 4, y - 3), 12
    LINE (320 + length, y)-(320 + length - 4, y + 3), 12
  ELSE
    LINE (320 + length, y)-(320 + length + 4, y - 3), 12
    LINE (320 + length, y)-(320 + length + 4, y + 3), 12
  END IF
END SUB

SUB Explode (x, y, r)
  FOR k = 1 TO r STEP 2
    CIRCLE (x, y), k, 12 + (k MOD 3)
    SOUND 60 + RND * 200, .3
  NEXT
  ' clear a round crater, one scan line at a time
  FOR dy = -r TO r
    dx = SQR(CLNG(r) * r - CLNG(dy) * dy)
    LINE (x - dx, y + dy)-(x + dx, y + dy), SKY
  NEXT
END SUB

SUB MakeBananas
  ' four rotations of a small crescent, captured with GET for XOR animation
  FOR f = 0 TO 3
    LINE (0, 0)-(9, 9), 0, BF
    SELECT CASE f
    CASE 0: CIRCLE (4, 4), 4, BANANACOL, 3.6, 5.8
    CASE 1: CIRCLE (4, 4), 4, BANANACOL, 5.2, 1.1
    CASE 2: CIRCLE (4, 4), 4, BANANACOL, .5, 2.7
    CASE 3: CIRCLE (4, 4), 4, BANANACOL, 2.0, 4.2
    END SELECT
    PSET (4, 4), 6
    GET (0, 0)-(8, 8), ban(f, 0)
  NEXT
  LINE (0, 0)-(9, 9), 0, BF
END SUB

SUB MakeSkyline
  CLS
  LINE (0, 0)-(639, 479), SKY, BF
  DrawMoon
  ' a few stars
  FOR i = 1 TO 60
    PSET (RND * 639, RND * 250), 15
  NEXT
  x = 0: nb = 0
  DO
    nb = nb + 1
    bw(nb) = 40 + INT(RND * 45)
    IF x + bw(nb) > 639 THEN bw(nb) = 640 - x
    bh(nb) = 90 + INT(RND * 230)
    bx(nb) = x
    c = 4 + INT(RND * 3)
    IF c = 6 THEN c = 3
    LINE (x, 460 - bh(nb))-(x + bw(nb) - 2, 460), c, BF
    FOR wy = 460 - bh(nb) + 8 TO 450 STEP 16
      FOR wx = x + 5 TO x + bw(nb) - 10 STEP 11
        IF RND < .6 THEN colr = WINDOWLIT ELSE colr = WINDOWDARK
        LINE (wx, wy)-(wx + 4, wy + 7), colr, BF
      NEXT
    NEXT
    x = x + bw(nb)
  LOOP WHILE x < 640 AND nb < 40
  LINE (0, 461)-(639, 479), 2, BF
  ' robots on the second building from each end
  k = 2: rx(1) = bx(k) + bw(k) \ 2: ry(1) = 460 - bh(k)
  k = nb - 1: rx(2) = bx(k) + bw(k) \ 2: ry(2) = 460 - bh(k)
  DrawRobot rx(1), ry(1), 0
  DrawRobot rx(2), ry(2), 0
  wind! = INT(RND * 21) - 10
  DrawWind
END SUB

SUB Scores
  COLOR 15
  LOCATE 29, 36
  PRINT USING "# > Score < #"; wins(1); wins(2);
END SUB

FUNCTION Throw (who, angle!, speed!)
  x0! = rx(who): y0! = ry(who) - 36
  a! = angle! * 3.14159 / 180
  IF who = 2 THEN dir = -1 ELSE dir = 1
  DrawRobot rx(who), ry(who), who
  PLAY "MB O3 T255 L64 C"
  vx! = dir * speed! * COS(a!): vy! = -speed! * SIN(a!)
  t! = 0: f = 0: drawn = 0
  Throw = 0
  DO
    t! = t! + .05
    x = x0! + vx! * t! + .5 * wind! * t! * t!
    y = y0! + vy! * t! + .5 * GRAVITY * t! * t!
    IF drawn THEN PUT (px, py), ban(pf, 0), XOR
    drawn = 0
    IF x < 0 OR x > 630 OR y > 470 THEN EXIT DO
    IF y >= 0 THEN
      ' what is at the banana's position?
      c = POINT(x + 4, y + 4)
      IF c <> SKY AND c <> 15 AND c <> 0 THEN
        ' a robot?
        FOR r = 1 TO 2
          IF ABS(x + 4 - rx(r)) < 14 AND y + 4 > ry(r) - 38 AND y + 4 < ry(r) + 2 THEN
            Explode rx(r), ry(r) - 16, 40
            ' hitting yourself scores for the other robot
            IF r = who THEN wins(3 - who) = wins(3 - who) + 1 ELSE wins(who) = wins(who) + 1
            Throw = -1
            EXIT FUNCTION
          END IF
        NEXT
        Explode x + 4, y + 4, 14
        EXIT DO
      END IF
      IF x >= 0 AND x <= 630 AND y <= 470 THEN
        f = (f + 1) MOD 4
        PUT (x, y), ban(f, 0), XOR
        px = x: py = y: pf = f: drawn = -1
      END IF
    END IF
    WAIT &H3DA, 8
  LOOP
  DrawRobot rx(who), ry(who), 0
END FUNCTION
