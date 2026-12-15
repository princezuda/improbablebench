PLAY "T120 O3 L4 C D E8 F#8 G2. P4 >C <<B- MN N46 ML A16 MS A"
SOUND 440, 18.2
BEEP
ON TIMER(1) GOSUB Tick
TIMER ON
t! = TIMER
DO: LOOP UNTIL ticks >= 2
TIMER OFF
PRINT "ticks"; ticks
ON KEY(11) GOSUB UpKey
KEY(11) ON
DO
  k$ = INKEY$
  IF k$ = "q" THEN EXIT DO
LOOP
PRINT "ups"; ups
END
Tick:
ticks = ticks + 1
RETURN
UpKey:
ups = ups + 1
RETURN
