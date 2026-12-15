' PLASMA.BAS - a SCREEN 13 plasma with palette cycling
'
' The picture is drawn once from a sum of sine waves; the motion comes
' entirely from rotating the palette, first through the DAC ports
' (OUT &H3C8 / &H3C9), then with PALETTE USING. Colours 1-254 cycle while
' 0 stays black and 255 white for the caption. Any key quits.

DEFINT A-Z
CONST RAMP = 254
DIM SHARED r(RAMP - 1), g(RAMP - 1), b(RAMP - 1)
DIM ramp&(RAMP - 1), pal&(255)
DIM sine(255)

SCREEN 13
PALETTE 255, 63 + 256& * 63 + 65536 * 63
' a smooth colour ramp: red -> yellow -> green -> cyan -> blue -> magenta
FOR i = 0 TO RAMP - 1
  ph! = i / RAMP * 6.28318
  r(i) = 32 + 31 * SIN(ph!)
  g(i) = 32 + 31 * SIN(ph! + 2.0944)
  b(i) = 32 + 31 * SIN(ph! + 4.18879)
  ramp&(i) = r(i) + 256& * g(i) + 65536 * b(i)
NEXT
FOR i = 0 TO 255
  sine(i) = 64 * SIN(i / 256 * 6.28318)
NEXT

LOCATE 12, 12: PRINT "drawing plasma..."
' 2x2 blocks keep the drawing quick
FOR y = 0 TO 199 STEP 2
  FOR x = 0 TO 319 STEP 2
    c = sine((x * 2) AND 255) + sine((y * 3) AND 255) + sine((x + y) AND 255) + sine(((x - y) \ 2) AND 255)
    LINE (x, y)-(x + 1, y + 1), 1 + ((c + 256) AND 255) * 253& \ 255, BF
  NEXT
  IF INKEY$ <> "" THEN SCREEN 0: END
NEXT
COLOR 255
LOCATE 1, 1: PRINT "  palette cycling - any key quits  ";

' phase 1: program the DAC directly
FOR frame = 0 TO 63
  OUT &H3C8, 1
  FOR i = 1 TO RAMP
    j = (i - 1 + frame * 4) MOD RAMP
    OUT &H3C9, r(j): OUT &H3C9, g(j): OUT &H3C9, b(j)
  NEXT
  WAIT &H3DA, 8
  IF INKEY$ <> "" THEN GOTO done
NEXT

' phase 2: PALETTE USING sets all 256 colours from an array
pal&(0) = 0
pal&(255) = 63 + 256& * 63 + 65536 * 63
shift = 0
DO
  shift = (shift + 3) MOD RAMP
  FOR i = 1 TO RAMP
    pal&(i) = ramp&((i - 1 + shift) MOD RAMP)
  NEXT
  PALETTE USING pal&(0)
  WAIT &H3DA, 8
LOOP WHILE INKEY$ = ""

done:
SCREEN 0
WIDTH 80
PRINT "Plasma finished."
END
