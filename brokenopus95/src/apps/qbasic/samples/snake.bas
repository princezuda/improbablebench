' SNAKE.BAS - Slither, a snake game for Infinity BASIC
'
' Steer with the arrow keys, eat the diamonds and do not bite the wall or
' yourself. P pauses, Q quits. Every five diamonds the snake speeds up.

DEFINT A-Z
DECLARE SUB DrawArena ()
DECLARE SUB PlaceFood ()
DECLARE SUB ShowScore ()
DECLARE SUB Delay (secs!)
DECLARE FUNCTION PlayGame& ()
DECLARE SUB Center (row, text$, colr)

CONST MAXLEN = 2000
CONST LEFTC = 2, RIGHTC = 79, TOPR = 3, BOTR = 24

DIM SHARED sx(MAXLEN), sy(MAXLEN)
DIM SHARED grid(80, 25)
DIM SHARED foodx, foody, eaten
DIM SHARED score AS LONG, hiscore AS LONG

RANDOMIZE TIMER
SCREEN 0
WIDTH 80, 25
DO
  COLOR 7, 0
  CLS
  Center 6, "S L I T H E R", 14
  Center 8, "a snake game for Infinity BASIC", 7
  Center 11, "Arrow keys steer   P pauses   Q quits", 11
  Center 13, "Eat the " + CHR$(4) + " diamonds to grow", 10
  IF hiscore > 0 THEN Center 16, "High score:" + STR$(hiscore), 15
  Center 20, "Press any key to start", 15
  DO: k$ = INKEY$: LOOP WHILE k$ = ""
  IF UCASE$(k$) = "Q" OR k$ = CHR$(27) THEN EXIT DO
  s& = PlayGame&
  IF s& > hiscore THEN hiscore = s&
  Center 12, " GAME OVER ", 12
  Center 14, " Score:" + STR$(s&) + " ", 15
  PLAY "MF T180 O3 L8 G F E D C4"
  Center 16, " Play again? (Y/N) ", 14
  DO
    k$ = UCASE$(INKEY$)
  LOOP UNTIL k$ = "Y" OR k$ = "N" OR k$ = CHR$(27)
LOOP UNTIL k$ <> "Y"
COLOR 7, 0
CLS
PRINT "Thanks for playing Slither."
END

SUB Center (row, text$, colr)
  COLOR colr, 0
  LOCATE row, 41 - LEN(text$) \ 2
  PRINT text$;
END SUB

SUB Delay (secs!)
  start! = TIMER
  DO
    now! = TIMER
    IF now! < start! THEN EXIT DO
  LOOP WHILE now! - start! < secs!
END SUB

SUB DrawArena
  COLOR 7, 0
  CLS
  COLOR 9, 0
  LOCATE TOPR - 1, LEFTC - 1: PRINT CHR$(201); STRING$(RIGHTC - LEFTC + 1, 205); CHR$(187);
  FOR r = TOPR TO BOTR
    LOCATE r, LEFTC - 1: PRINT CHR$(186);
    LOCATE r, RIGHTC + 1: PRINT CHR$(186);
  NEXT
  LOCATE BOTR + 1, LEFTC - 1: PRINT CHR$(200); STRING$(RIGHTC - LEFTC + 1, 205); CHR$(188);
  COLOR 15, 1
  LOCATE 1, 1: PRINT SPACE$(80);
  LOCATE 1, 3: PRINT "SLITHER";
  LOCATE 1, 60: PRINT "Q=quit  P=pause";
END SUB

SUB PlaceFood
  DO
    foodx = LEFTC + INT(RND * (RIGHTC - LEFTC + 1))
    foody = TOPR + INT(RND * (BOTR - TOPR + 1))
  LOOP WHILE grid(foodx, foody) <> 0
  COLOR 12, 0
  LOCATE foody, foodx: PRINT CHR$(4);
END SUB

FUNCTION PlayGame&
  DrawArena
  FOR x = 0 TO 80
    FOR y = 0 TO 25
      grid(x, y) = 0
    NEXT y
  NEXT x
  score = 0: eaten = 0
  ' the body is a ring buffer from tail to head
  tail = 0: head = 4
  FOR i = 0 TO 4
    sx(i) = 36 + i: sy(i) = 13
    grid(sx(i), sy(i)) = 1
    COLOR 2, 0: LOCATE sy(i), sx(i): PRINT CHR$(219);
  NEXT
  dx = 1: dy = 0
  grow = 0
  speed! = .11
  PlaceFood
  ShowScore
  DO
    k$ = INKEY$
    SELECT CASE k$
    CASE CHR$(0) + "H": IF dy = 0 THEN dx = 0: dy = -1
    CASE CHR$(0) + "P": IF dy = 0 THEN dx = 0: dy = 1
    CASE CHR$(0) + "K": IF dx = 0 THEN dx = -1: dy = 0
    CASE CHR$(0) + "M": IF dx = 0 THEN dx = 1: dy = 0
    CASE "p", "P"
      COLOR 30, 1: LOCATE 1, 36: PRINT "PAUSED";
      DO: LOOP WHILE INKEY$ = ""
      COLOR 15, 1: LOCATE 1, 36: PRINT SPACE$(6);
    CASE "q", "Q", CHR$(27)
      EXIT DO
    END SELECT
    nx = sx(head) + dx: ny = sy(head) + dy
    IF nx < LEFTC OR nx > RIGHTC OR ny < TOPR OR ny > BOTR THEN EXIT DO
    IF grid(nx, ny) THEN EXIT DO
    ' old head becomes body
    COLOR 2, 0: LOCATE sy(head), sx(head): PRINT CHR$(219);
    head = (head + 1) MOD (MAXLEN + 1)
    sx(head) = nx: sy(head) = ny
    grid(nx, ny) = 1
    COLOR 10, 0: LOCATE ny, nx: PRINT CHR$(219);
    IF nx = foodx AND ny = foody THEN
      eaten = eaten + 1
      score = score + 10 * (1 + eaten \ 5)
      grow = grow + 3
      SOUND 900, 1
      IF eaten MOD 5 = 0 AND speed! > .03 THEN speed! = speed! - .015
      ShowScore
      PlaceFood
    END IF
    IF grow > 0 THEN
      grow = grow - 1
    ELSE
      grid(sx(tail), sy(tail)) = 0
      LOCATE sy(tail), sx(tail): PRINT " ";
      tail = (tail + 1) MOD (MAXLEN + 1)
    END IF
    Delay speed!
  LOOP
  SOUND 120, 6
  PlayGame& = score
END FUNCTION

SUB ShowScore
  COLOR 15, 1
  LOCATE 1, 20: PRINT USING "Score: ######   Length: ####"; score; eaten * 3 + 5;
END SUB
