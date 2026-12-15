' PONG.BAS - Paddle Ball for Infinity BASIC
'
' You are the left paddle: Up/Down arrows (or A/Z) move it. The computer
' plays the right paddle. First to 7 points wins. Esc quits.

DEFINT A-Z
DECLARE SUB DrawCourt ()
DECLARE SUB DrawScore ()
DECLARE SUB Paddle (x, y, c)
DECLARE SUB Serve (dirn)
DECLARE SUB Pause (secs!)

CONST PW = 4, PH = 30, TOP = 12, BOTTOM = 187, LEFTX = 8, RIGHTX = 308
CONST BG = 0, FG = 15, NET = 8

DIM SHARED bx!, by!, vx!, vy!
DIM SHARED ply, cpy, pscore, cscore

SCREEN 13
RANDOMIZE TIMER
ply = 90: cpy = 90
DrawCourt
DrawScore
Serve 1
DO
  ' --- player
  k$ = INKEY$
  oldp = ply
  SELECT CASE k$
  CASE CHR$(0) + "H", "a", "A": ply = ply - 8
  CASE CHR$(0) + "P", "z", "Z": ply = ply + 8
  CASE CHR$(27): EXIT DO
  END SELECT
  IF ply < TOP THEN ply = TOP
  IF ply > BOTTOM - PH THEN ply = BOTTOM - PH
  IF ply <> oldp THEN Paddle LEFTX, oldp, BG: Paddle LEFTX, ply, FG
  ' --- computer: follows the ball, a little slower than it
  oldc = cpy
  target = by! - PH \ 2
  IF vx! > 0 THEN
    IF cpy < target - 2 THEN cpy = cpy + 3
    IF cpy > target + 2 THEN cpy = cpy - 3
  END IF
  IF cpy < TOP THEN cpy = TOP
  IF cpy > BOTTOM - PH THEN cpy = BOTTOM - PH
  IF cpy <> oldc THEN Paddle RIGHTX, oldc, BG: Paddle RIGHTX, cpy, 12
  ' --- ball
  LINE (bx!, by!)-(bx! + 3, by! + 3), BG, BF
  bx! = bx! + vx!: by! = by! + vy!
  IF by! < TOP THEN by! = TOP: vy! = -vy!: SOUND 440, .3
  IF by! > BOTTOM - 3 THEN by! = BOTTOM - 3: vy! = -vy!: SOUND 440, .3
  IF bx! <= LEFTX + PW AND bx! > LEFTX - 4 AND by! + 3 >= ply AND by! <= ply + PH THEN
    vx! = ABS(vx!) * 1.05
    vy! = vy! + (by! - (ply + PH / 2)) / 8
    bx! = LEFTX + PW + 1
    SOUND 880, .5
  END IF
  IF bx! + 3 >= RIGHTX AND bx! < RIGHTX + 4 AND by! + 3 >= cpy AND by! <= cpy + PH THEN
    vx! = -ABS(vx!) * 1.05
    vy! = vy! + (by! - (cpy + PH / 2)) / 8
    bx! = RIGHTX - 4
    SOUND 660, .5
  END IF
  IF vx! > 6 THEN vx! = 6
  IF vx! < -6 THEN vx! = -6
  IF vy! > 5 THEN vy! = 5
  IF vy! < -5 THEN vy! = -5
  IF bx! < 0 THEN
    cscore = cscore + 1: DrawScore: SOUND 150, 4: Serve 1
  ELSEIF bx! > 316 THEN
    pscore = pscore + 1: DrawScore: SOUND 1200, 2: Serve -1
  END IF
  IF pscore = 7 OR cscore = 7 THEN EXIT DO
  ' redraw the net where the ball may have crossed it
  IF bx! > 150 AND bx! < 166 THEN LINE (159, TOP)-(159, BOTTOM), NET, , &HF0F0
  LINE (bx!, by!)-(bx! + 3, by! + 3), 14, BF
  Pause .02
LOOP
COLOR 14
LOCATE 12, 14
IF pscore = 7 THEN PRINT "YOU WIN!" ELSE IF cscore = 7 THEN PRINT "CPU WINS" ELSE PRINT "BYE"
IF pscore = 7 THEN PLAY "MF T160 O4 L8 C E G >C4" ELSE PLAY "MF T160 O2 L8 G E C4"
LOCATE 14, 11: PRINT "press any key";
DO: LOOP WHILE INKEY$ = ""
SCREEN 0: WIDTH 80
END

SUB DrawCourt
  CLS
  LINE (0, TOP - 2)-(319, TOP - 1), 7, BF
  LINE (0, BOTTOM + 1)-(319, BOTTOM + 2), 7, BF
  LINE (159, TOP)-(159, BOTTOM), NET, , &HF0F0
  Paddle LEFTX, ply, FG
  Paddle RIGHTX, cpy, 12
END SUB

SUB DrawScore
  COLOR 15
  LOCATE 1, 15: PRINT USING "##"; pscore;
  LOCATE 1, 24: PRINT USING "##"; cscore;
  COLOR 7
  LOCATE 25, 5: PRINT "Up/Down move   Esc quits";
END SUB

SUB Paddle (x, y, c)
  LINE (x, y)-(x + PW - 1, y + PH - 1), c, BF
END SUB

SUB Pause (secs!)
  t! = TIMER
  DO: LOOP WHILE TIMER - t! < secs! AND TIMER >= t!
END SUB

SUB Serve (dirn)
  LINE (bx!, by!)-(bx! + 3, by! + 3), BG, BF
  bx! = 158: by! = 60 + RND * 80
  vx! = 2.5 * dirn
  vy! = (RND * 3) - 1.5
  Pause .5
END SUB
