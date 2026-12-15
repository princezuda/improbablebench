' DRAWPLAY.BAS - a tour of the DRAW and PLAY macro languages
'
' Each scene is drawn with DRAW strings (moves, angles, scaling, painting)
' while a tune plays with PLAY. Press a key to go to the next scene,
' Esc to quit.

DEFINT A-Z
DECLARE SUB Title (t$)
DECLARE SUB WaitKey ()
DECLARE SUB Star (x, y, size, c)

DIM SHARED quit
SCREEN 12

' ---------------------------------------------------------------- scene 1
Title "Scene 1: a house drawn with U D L R E F G H and P (paint)"
PSET (220, 380), 15
DRAW "C15 S8 R40 U24 L40 D24 BU24 E20 F20 BD12 BL14 P6,15"
DRAW "BM240,380 C14 U10 R6 D10 BM260,368 P14,14"
DRAW "BM225,358 C11 R6 U6 L6 D6 BM268,358 R6 U6 L6 D6"
PLAY "MB T140 O3 L8 C C G G A A G4 F F E E D D C4"
WaitKey

' ---------------------------------------------------------------- scene 2
IF NOT quit THEN
  CLS
  Title "Scene 2: TA turns - a flower of rotated squares"
  FOR a = 0 TO 345 STEP 15
    PSET (320, 250), 0
    c = 9 + (a \ 15) MOD 7
    DRAW "C" + STR$(c) + " TA" + STR$(a) + " S4 U60 R60 D60 L60"
  NEXT
  DRAW "TA0"
  PLAY "MB T160 O4 L16 E D C D E E E8 D D D8 E G G8"
  WaitKey
END IF

' ---------------------------------------------------------------- scene 3
IF NOT quit THEN
  CLS
  Title "Scene 3: stars of every size (S scales the moves)"
  FOR i = 1 TO 12
    Star 60 + (i - 1) * 48, 150 + (i MOD 3) * 90, i, 9 + i MOD 7
  NEXT
  PLAY "MB T120 O3 L4 E G >C8 <B8 A G E2 F A >D8 C8 <B A G2"
  WaitKey
END IF

' ---------------------------------------------------------------- scene 4
IF NOT quit THEN
  CLS
  Title "Scene 4: a spiral - one DRAW step per note"
  PSET (320, 260), 0
  DRAW "C14"
  n = 0
  FOR i = 1 TO 90
    DRAW "TA" + STR$(i * 12) + " U" + STR$(2 + i \ 2)
    IF i MOD 6 = 0 THEN
      n = (n MOD 7) + 1
      PLAY "MF T255 O4 L32 N" + STR$(36 + n * 2)
    END IF
  NEXT
  DRAW "TA0"
  WaitKey
END IF

' ---------------------------------------------------------------- scene 5
IF NOT quit THEN
  CLS
  Title "Scene 5: PLAY styles - staccato, normal and legato"
  COLOR 15
  LOCATE 8, 20: PRINT "MS  staccato"
  PLAY "MF T150 MS O3 L8 C D E F G A B >C"
  LOCATE 10, 20: PRINT "MN  normal"
  PLAY "MF T150 MN O3 L8 C D E F G A B >C"
  LOCATE 12, 20: PRINT "ML  legato"
  PLAY "MF T150 ML O3 L8 C D E F G A B >C"
  LOCATE 14, 20: PRINT "dotted notes, rests and sharps"
  PLAY "MF T150 MN O3 L4 C. D8 E P8 F#8 G2."
  WaitKey
END IF
SCREEN 0
WIDTH 80
PRINT "DRAW and PLAY tour finished."
END

SUB Star (x, y, size, c)
  PSET (x, y), 0
  DRAW "C" + STR$(c) + " S" + STR$(size) + " BU6 F2 R6 G5 F3 H6 G6 E3 H5 R6 E2"
END SUB

SUB Title (t$)
  LINE (0, 0)-(639, 32), 1, BF
  COLOR 15
  LOCATE 2, (80 - LEN(t$)) \ 2
  PRINT t$
  COLOR 7
  LOCATE 29, 26: PRINT "any key: next    Esc: quit";
END SUB

SUB WaitKey
  DO
    k$ = INKEY$
  LOOP WHILE k$ = ""
  IF k$ = CHR$(27) THEN quit = -1
END SUB
