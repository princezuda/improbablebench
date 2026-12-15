' ADVENTUR.BAS - The Keeper's Lamp, a small text adventure
'
' The lighthouse lamp has gone dark and a ship is due tonight. Explore,
' collect what you need and light the lamp. Type two-word commands such as
' GO NORTH (or just N), TAKE KEY, DROP MAP, OPEN DOOR, LIGHT LAMP, LOOK,
' INVENTORY (I), HELP and QUIT.

DEFINT A-Z
DECLARE SUB Describe ()
DECLARE SUB Say (t$)
DECLARE FUNCTION FindObject (n$)
DECLARE FUNCTION Carrying ()

CONST NROOMS = 8, NOBJ = 7, CARRIED = -1
TYPE Room
  title AS STRING * 24
  north AS INTEGER
  south AS INTEGER
  east AS INTEGER
  west AS INTEGER
  up AS INTEGER
  down AS INTEGER
END TYPE

DIM SHARED rooms(1 TO NROOMS) AS Room
DIM SHARED desc$(1 TO NROOMS)
DIM SHARED oname$(1 TO NOBJ), odesc$(1 TO NOBJ), oloc(1 TO NOBJ)
DIM SHARED here, doorOpen, lampLit, moves

' rooms: title, N S E W U D, description
FOR i = 1 TO NROOMS
  READ t$, rooms(i).north, rooms(i).south, rooms(i).east, rooms(i).west, rooms(i).up, rooms(i).down
  rooms(i).title = t$
  READ desc$(i)
NEXT
FOR i = 1 TO NOBJ
  READ oname$(i), oloc(i), odesc$(i)
NEXT

DATA "Rocky Beach", 2, 0, 3, 0, 0, 0
DATA "Waves hiss over black stones. A path climbs north to the lighthouse and a boathouse stands to the east."
DATA "Lighthouse Door", 0, 1, 0, 4, 0, 0
DATA "A heavy oak door blocks the tower. A small garden lies to the west."
DATA "Boathouse", 0, 0, 0, 1, 0, 0
DATA "Nets and oars hang from the rafters. It smells of tar and salt."
DATA "Keeper's Garden", 0, 0, 2, 0, 0, 5
DATA "Wind-bent herbs grow between stones. A trapdoor leads down into a cellar."
DATA "Cellar", 0, 0, 0, 0, 4, 0
DATA "Cool and damp. Shelves of jars line the walls."
DATA "Tower Stairs", 0, 2, 0, 0, 7, 0
DATA "An iron staircase spirals upwards into the dark."
DATA "Lamp Room", 0, 0, 0, 0, 8, 6
DATA "The great lens sits cold in the middle of the room. A ladder goes up to the gallery."
DATA "Gallery", 0, 0, 0, 0, 0, 7
DATA "A narrow balcony circles the top of the tower. Far out, a ship's light blinks."

DATA "KEY", 3, "a brass key, green with age"
DATA "OIL", 5, "a can of lamp oil"
DATA "MATCHES", 4, "a tin of matches, still dry"
DATA "MAP", 1, "a soggy chart of the coast"
DATA "SPYGLASS", 8, "a keeper's spyglass"
DATA "LENS", 7, "the great lens, far too heavy to move"
DATA "NOTE", 6, "a note: 'Oil first, then flame. - K.'"

CLS
COLOR 14: PRINT "THE KEEPER'S LAMP"
COLOR 7: PRINT "The lighthouse is dark and a ship is due tonight. Type HELP for commands."
PRINT
here = 1
Describe
DO
  PRINT
  COLOR 15
  LINE INPUT "> "; cmd$
  COLOR 7
  cmd$ = UCASE$(LTRIM$(RTRIM$(cmd$)))
  IF cmd$ = "" THEN
    Say "Say something."
  ELSE
    moves = moves + 1
    sp = INSTR(cmd$, " ")
    IF sp THEN
      verb$ = LEFT$(cmd$, sp - 1): noun$ = LTRIM$(MID$(cmd$, sp + 1))
    ELSE
      verb$ = cmd$: noun$ = ""
    END IF
    IF verb$ = "GO" OR verb$ = "WALK" THEN verb$ = LEFT$(noun$, 1): noun$ = ""
    SELECT CASE verb$
    CASE "N", "NORTH", "S", "SOUTH", "E", "EAST", "W", "WEST", "U", "UP", "D", "DOWN"
      SELECT CASE LEFT$(verb$, 1)
      CASE "N": dest = rooms(here).north
      CASE "S": dest = rooms(here).south
      CASE "E": dest = rooms(here).east
      CASE "W": dest = rooms(here).west
      CASE "U": dest = rooms(here).up
      CASE "D": dest = rooms(here).down
      END SELECT
      IF here = 2 AND LEFT$(verb$, 1) = "N" THEN
        IF doorOpen THEN dest = 6 ELSE Say "The oak door is shut.": dest = -1
      END IF
      IF dest > 0 THEN
        here = dest
        Describe
      ELSEIF dest = 0 THEN
        Say "You cannot go that way."
      END IF
    CASE "LOOK", "L"
      Describe
    CASE "I", "INV", "INVENTORY"
      IF Carrying = 0 THEN
        Say "You are empty-handed."
      ELSE
        PRINT "You carry:"
        FOR i = 1 TO NOBJ
          IF oloc(i) = CARRIED THEN PRINT "  "; odesc$(i)
        NEXT
      END IF
    CASE "TAKE", "GET"
      k = FindObject(noun$)
      IF k = 0 THEN
        Say "You see no such thing here."
      ELSEIF oloc(k) = CARRIED THEN
        Say "You already have it."
      ELSEIF oloc(k) <> here THEN
        Say "You see no such thing here."
      ELSEIF oname$(k) = "LENS" THEN
        Say "It weighs as much as a cow."
      ELSEIF Carrying >= 4 THEN
        Say "Your hands are full."
      ELSE
        oloc(k) = CARRIED
        Say "Taken."
      END IF
    CASE "DROP"
      k = FindObject(noun$)
      IF k = 0 THEN
        Say "You have no such thing."
      ELSEIF oloc(k) <> CARRIED THEN
        Say "You have no such thing."
      ELSE
        oloc(k) = here
        Say "Dropped."
      END IF
    CASE "READ", "EXAMINE", "X"
      k = FindObject(noun$)
      IF k = 0 THEN
        Say "Nothing special."
      ELSEIF oloc(k) = CARRIED OR oloc(k) = here THEN
        Say "It is " + odesc$(k) + "."
      ELSE
        Say "You see no such thing here."
      END IF
    CASE "OPEN", "UNLOCK"
      IF here <> 2 THEN
        Say "There is nothing to open here."
      ELSEIF doorOpen THEN
        Say "It is already open."
      ELSEIF oloc(FindObject("KEY")) <> CARRIED THEN
        Say "It is locked."
      ELSE
        doorOpen = -1
        Say "The key turns with a groan and the door swings open."
        SOUND 200, 3
      END IF
    CASE "LIGHT", "FILL"
      IF here <> 7 THEN
        Say "There is nothing here to light."
      ELSEIF oloc(FindObject("OIL")) <> CARRIED THEN
        Say "The lamp is dry. It needs oil."
      ELSEIF oloc(FindObject("MATCHES")) <> CARRIED THEN
        Say "You have nothing to light it with."
      ELSE
        lampLit = -1
        COLOR 14
        Say "You pour in the oil and strike a match. The lamp roars into light and the"
        Say "great lens throws its beam across the sea. Far out, the ship turns safely."
        PLAY "MF T120 O3 L8 C E G >C4 <G8 >C2"
        PRINT
        PRINT "You win in"; moves; "moves."
        EXIT DO
      END IF
    CASE "HELP", "H", "?"
      Say "Directions: N S E W U D.  Also: LOOK, TAKE x, DROP x, READ x, OPEN, LIGHT,"
      Say "INVENTORY and QUIT."
    CASE "QUIT", "Q"
      EXIT DO
    CASE ELSE
      Say "I don't know how to " + LCASE$(verb$) + "."
    END SELECT
  END IF
LOOP
PRINT "Goodbye."
END

FUNCTION Carrying
  n = 0
  FOR i = 1 TO NOBJ
    IF oloc(i) = CARRIED THEN n = n + 1
  NEXT
  Carrying = n
END FUNCTION

SUB Describe
  COLOR 11
  PRINT RTRIM$(rooms(here).title)
  COLOR 7
  Say desc$(here)
  IF here = 7 AND lampLit THEN Say "The lamp is blazing."
  FOR i = 1 TO NOBJ
    IF oloc(i) = here THEN Say "You see " + odesc$(i) + "."
  NEXT
END SUB

FUNCTION FindObject (n$)
  FindObject = 0
  IF n$ = "" THEN EXIT FUNCTION
  FOR i = 1 TO NOBJ
    IF oname$(i) = n$ OR LEFT$(oname$(i), LEN(n$)) = n$ THEN
      FindObject = i
      EXIT FUNCTION
    END IF
  NEXT
END FUNCTION

SUB Say (t$)
  ' word-wrap at the screen width
  w$ = t$
  DO WHILE LEN(w$) > 78
    cut = 78
    DO WHILE cut > 1 AND MID$(w$, cut, 1) <> " "
      cut = cut - 1
    LOOP
    PRINT LEFT$(w$, cut)
    w$ = MID$(w$, cut + 1)
  LOOP
  PRINT w$
END SUB
