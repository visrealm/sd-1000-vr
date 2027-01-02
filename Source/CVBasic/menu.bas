	'
	' SD-1000-VR menu (the PiCOLECO-VR menu, for the SG-1000 / SC-3000)
	'
	' Runs out of the cartridge's RAM. Based on the original SD-1000 menu
	' (splash.bas) by Andrea Ottaviani.
	'
	' - Title screen: title.bas (tools/mktitle.py), plus version / VDP lines
	' - File list: 80x48 on a PICO9918 (firmware 1.1+), 80x24 on an F18A,
	'   40x24 on a TMS9928A
	'
	' The menu writes command n to $B000, having written the entry it is about
	' to $B001. The firmware answers through the info block at $A000 and bumps
	' INFO_SEQ when it is done. See MENU PROTOCOL in sega_cart.c.
	'

	CONST #INFO      = $A000
	CONST #INFO_SEQ  = $A003	' incremented by the firmware after every command
	CONST #INFO_STAT = $A004	' 0 = ok, 1 = INFO_MSG holds an error message
	CONST #INFO_PGTX = $A00A	' "1/3", 6 characters
	CONST #INFO_USB  = $A005	' 1 while a PC is connected over USB
	CONST #INFO_PAGE = $A006	' page, counting from 0
	CONST #INFO_N    = $A008	' entries on this page
	CONST #INFO_TOTAL = $A009	' entries in the directory
	CONST #INFO_VER  = $A010	' firmware version, 16 characters
	CONST #INFO_BLD  = $A020	' build date, 16 characters
	CONST #INFO_PATH = $A030	' current directory, 48 characters
	CONST #INFO_MSG  = $A060	' message, 31 characters
	CONST #INFO_SEL  = $A07F	' entry to start on
	CONST #INFO_OPTS = $AAA0	' from SD1000.CFG: 1 = no 80 columns, 2 = no 48 rows, 4 = no title
	CONST #INFO_KEYS = $AAA4	' 12 bytes: number key 0-9 has a ROM to start (10, 11 unused)
	CONST #INFO_SUM  = $AA80	' "12 items, 14.9M free", 32 characters
	CONST #INFO_SMS  = $AAB0	' what .sms files need that this VDP is not, zero terminated
	CONST #ENTRIES   = $A080	' up to 40 entries of ENT_LEN bytes
	CONST ENT_LEN    = 64		' flags, size text (6), type text (8), ..., name at +16 (48)
	CONST ENT_SIZE   = 1
	CONST ENT_TYPE   = 7
	CONST ENT_NAME   = 16

	CONST #CMD       = $B000
	CONST CMD_LIST   = 1
	CONST CMD_RUN    = 2
	CONST CMD_NEXT   = 3
	CONST CMD_PREV   = 4
	CONST CMD_UP     = 5
	CONST CMD_HELLO  = 6
	CONST CMD_DETAIL = 7		' describe the selection (48 rows only)
	CONST CMD_KEY = $60		' + key: start the ROM SD1000.CFG gives it
	CONST CMD_VDP = $50		' + VDP_TMS / VDP_F18A / VDP_PICO: which VDP this is
	CONST CMD_SMS = $70		' + SMS_*: can it show Master System games
	CONST CMD_VDPVER = $80		' + PICO9918 firmware version
	CONST CMD_PAGELEN = $20	' + entries wanted per page
	CONST #SELECT    = $B001

	CONST VDP_TMS    = 0
	CONST VDP_F18A   = 1
	CONST VDP_PICO   = 2

	' Master System games: the VDP is one, or why not
	CONST SMS_OK     = 0
	CONST SMS_BASE   = 1		' a PICO9918 which could be, but its base VDP is another
	CONST SMS_OLD    = 2		' a PICO9918 whose firmware does not have it
	CONST SMS_NONE   = 3		' not a PICO9918

	' flags of an entry, and of a number key's ROM
	CONST ENT_DIR    = 1
	CONST ENT_BIG    = 2
	CONST ENT_SMS    = 4

	' the PICO9918's configuration, read through status register 12
	CONST CONF_VERSION = 2		' major, minor nibbles
	CONST CONF_BASE  = 15		' the base VDP...
	CONST BASE_SMS   = 3		' ...a Master System's
	CONST CONF_CAPS  = 205		' what the firmware has, from v2.0 ($FF = not written)
	CONST CAP_SMS    = 4

	CONST #NAMETAB   = $0800	' text mode name table (clear of CVBasic's sprite table)
	CONST #ATTRTAB   = $2000	' 80 column per-character colours

	' colours, 80 columns: foreground, background
	CONST ATTR_TEXT  = $E4		' grey on dark blue
	CONST ATTR_FRAME = $E4
	CONST ATTR_HEAD  = $F4		' white on dark blue
	CONST ATTR_DIR   = $B4		' light yellow on dark blue
	CONST ATTR_DIM   = $54		' light blue on dark blue
	CONST ATTR_SEL   = $17		' black on cyan
	CONST ATTR_SELDIR = $B7		' a folder's icon in the selected row: light yellow on cyan
	CONST ATTR_BAR   = $1E		' black on grey
	CONST ATTR_STAT  = $17		' black on cyan
	CONST ATTR_ERR   = $F6		' white on dark red

	CONST BOX_H      = 1
	CONST BOX_V      = 2
	CONST BOX_TL     = 3
	CONST BOX_TR     = 4
	CONST BOX_BL     = 5
	CONST BOX_BR     = 6
	CONST BOX_TRACK  = 7
	CONST BOX_THUMB  = 8
	CONST BOX_USB    = 9		' the USB symbol, three characters wide
	CONST BOX_SEP    = 12		' thin horizontal line
	CONST BOX_FOLDER = 13		' beside a directory's name, two characters wide

	CONST LIST_TOP   = 3		' first list row

	DIM lin(80)
	DIM att(80)

	' tell the firmware the menu has (re)started, before anything slow
	POKE #CMD, CMD_HELLO

	' At power-on we are running within milliseconds, which can be before the
	' VDP is: wait until video memory holds what is written to it.
	FOR #t = 0 TO 20000
		VPOKE $3FFF, $A5
		IF VPEEK($3FFF) = $A5 THEN
			VPOKE $3FFF, $5A
			IF VPEEK($3FFF) = $5A THEN EXIT FOR
		END IF
	NEXT #t

	GOSUB vdp_detect

	'
	' Title screen
	'
	' wait for the firmware (it may still be mounting the filesystem); its
	' answer carries the settings from SD1000.CFG
	VDP(1) = $A0		' (blank, but with the frame interrupt WAIT needs: the reset above turned it off)
	FOR #t = 0 TO 600
		IF PEEK(#INFO) = "P" AND PEEK(#INFO + 1) = "C" THEN EXIT FOR
		WAIT
	NEXT #t
	have_fw = (PEEK(#INFO) = "P" AND PEEK(#INFO + 1) = "C")
	opts = 0 : hot = 0 : asking = 0
	IF have_fw THEN opts = PEEK(#INFO_OPTS)

	IF (opts AND 4) = 0 THEN	' title=off skips all of this
		MODE 1
		SCREEN DISABLE
		GOSUB title_draw	' (rows 20-23 are left for these lines)
		ty = 22 : tcol = $E1
		IF vdp_type = VDP_PICO THEN
			#src = VARPTR title_pico(0) : GOSUB title_center
		ELSEIF vdp_type = VDP_F18A THEN
			#src = VARPTR title_f18a(0) : GOSUB title_center
		END IF
		IF have_fw THEN
			' "version  build date", centred
			lv = 0 : WHILE PEEK(#INFO_VER + lv) <> 0 AND lv < 16 : lv = lv + 1 : WEND
			lb = 0 : WHILE PEEK(#INFO_BLD + lb) <> 0 AND lb < 16 : lb = lb + 1 : WEND
			ty = 20 : tcol = $E1 : tx = (30 - lv - lb) / 2
			#src = #INFO_VER : tn = lv : GOSUB title_mem
			tx = tx + 2 : #src = #INFO_BLD : tn = lb : GOSUB title_mem
		END IF

		SCREEN ENABLE
		GOSUB jingle
		' a moment to read it; any button skips, a number key with a ROM starts it
		FOR #t = 0 TO 150
			WAIT
			IF cont1.button OR cont1.button2 THEN EXIT FOR
			GOSUB check_hot
			IF hot THEN EXIT FOR
		NEXT #t
	END IF

	'
	' File list
	'
	cmd = CMD_VDP + vdp_type : GOSUB do_cmd	' for the PC to show
	IF pico_ver THEN cmd = CMD_VDPVER + (pico_ver AND $7F) : GOSUB do_cmd
	cmd = CMD_SMS + sms : GOSUB do_cmd
	' a key that SD1000.CFG gives a ROM: start it (held down at power on
	' works too), unless it needs the warning, which comes once there is a screen
	IF hot = 0 THEN GOSUB check_hot
	IF hot THEN
		GOSUB hot_flags
		IF (flags AND ENT_SMS) = 0 OR sms = SMS_OK THEN GOSUB vdp_relock : cmd = CMD_KEY + hot - 1 : GOSUB do_cmd : hot = 0
	END IF
	' SD1000.CFG can also ask for less than the VDP can do
	c = opts
	IF c AND 2 THEN rows48 = 0
	IF c AND 1 THEN vdp_type = VDP_TMS : rows48 = 0	' from here on: lay it out as for a TMS9928A
	GOSUB text_init
	cmd = CMD_PAGELEN + list_rows : GOSUB do_cmd
	sel = PEEK(#INFO_SEL)		' where we were before the cart was reset
	IF sel >= PEEK(#INFO_N) THEN sel = 0
	GOSUB draw_frame
	GOSUB draw_page
	VDP(1) = $F0			' text mode, display on
	IF hot THEN GOSUB run_hot

main_loop:
	GOSUB wait_key
	IF key = 1 THEN		' up
		IF sel > 0 THEN old = sel : sel = sel - 1 : GOSUB move_sel
	ELSEIF key = 2 THEN	' down
		IF sel + 1 < count THEN old = sel : sel = sel + 1 : GOSUB move_sel
	ELSEIF key = 3 THEN	' left
		cmd = CMD_PREV : GOSUB do_cmd : sel = 0 : GOSUB draw_page
	ELSEIF key = 4 THEN	' right
		cmd = CMD_NEXT : GOSUB do_cmd : sel = 0 : GOSUB draw_page
	ELSEIF key = 8 THEN	' a key with a ROM of its own
		GOSUB run_hot
	ELSEIF key = 7 THEN	' the PC changed the files: show the new list
		IF sel >= PEEK(#INFO_N) THEN sel = 0
		GOSUB draw_page
	ELSEIF key >= 5 THEN	' either button: open / run
		IF count > 0 THEN GOSUB run_entry
	END IF
	GOTO main_loop

	' ------------------------------------------------------------------
	' Run the selected entry. For a ROM the firmware takes the console
	' away from us; we only come back here for a directory or an error.
	' ------------------------------------------------------------------
run_entry:	PROCEDURE
	#ent = #ENTRIES + sel * ENT_LEN
	flags = PEEK(#ent)		' (read now: opening a folder replaces the entries)
	isdir = flags AND ENT_DIR
	GOSUB sms_check
	IF go = 0 THEN RETURN
	IF isdir = 0 THEN
		c = 32 : GOSUB line_fill
		col = 1 : #src = VARPTR msg_loading(0) : GOSUB line_str
		#src = #ent + ENT_NAME : n = name_w : GOSUB line_mem
		row = rows - 1 : attr = ATTR_BAR : inv = 128 : GOSUB line_out
	END IF
	POKE #SELECT, sel + 1
	IF isdir = 0 THEN GOSUB vdp_relock
	cmd = CMD_RUN : GOSUB do_cmd
	IF isdir = 0 THEN GOSUB menu_back	' the ROM did not start
	IF PEEK(#INFO_STAT) THEN
		c = 32 : GOSUB line_fill
		col = 1 : #src = #INFO_MSG : n = 32 : GOSUB line_mem
		row = rows - 1 : attr = ATTR_ERR : inv = 128 : GOSUB line_out
		SOUND 0,800,12 : FOR c = 0 TO 20 : WAIT : NEXT c : SOUND 0,,0
		GOSUB wait_key
	END IF
	sel = 0
	GOSUB draw_page
	END

	' the same for the ROM of a number key
run_hot:	PROCEDURE
	GOSUB hot_flags
	GOSUB sms_check
	IF go THEN
		GOSUB vdp_relock
		cmd = CMD_KEY + hot - 1 : GOSUB do_cmd
		GOSUB menu_back
	END IF
	hot = 0
	END

hot_flags:	PROCEDURE
	flags = PEEK(#INFO_KEYS + hot - 1)
	END

	' go = 0 if flags are a Master System game's, this VDP can't show it, and
	' the answer to that is not to run it anyway
sms_check:	PROCEDURE
	go = 1
	IF (flags AND ENT_SMS) = 0 OR sms = SMS_OK THEN RETURN
	c = 32 : GOSUB line_fill
	col = 1 : #src = #INFO_SMS : GOSUB line_str
	row = rows - 2 : attr = ATTR_ERR : inv = 128 : GOSUB line_out
	c = 32 : GOSUB line_fill
	col = 1 : #src = VARPTR foot_sms(0) : GOSUB line_str
	row = rows - 1 : attr = ATTR_BAR : inv = 128 : GOSUB line_out
	asking = 1 : GOSUB wait_key : asking = 0
	IF key <> 5 AND key <> 6 THEN
		go = 0
		IF sel >= PEEK(#INFO_N) THEN sel = 0	' (the PC may have changed the list)
		GOSUB draw_page
	END IF
	END

	' issue command cmd and wait for the firmware to finish it
do_cmd:	PROCEDURE
	seq = PEEK(#INFO_SEQ)
	POKE #CMD, cmd
	FOR #t = 0 TO 900
		IF PEEK(#INFO_SEQ) <> seq THEN EXIT FOR
		WAIT
	NEXT #t
	END

	' ------------------------------------------------------------------
	' Controller: returns key = 1 up, 2 down, 3 left, 4 right, 5 button 1,
	' 6 button 2, 7 the list changed by itself. Up and down repeat while held.
	' ------------------------------------------------------------------
	' hot = 1 + the number key held down (0-9) if
	' SD1000.CFG gives that key a ROM, otherwise 0
check_hot:	PROCEDURE
	hot = 0
	kp = cont1.key
	IF kp < 12 THEN
		IF PEEK(#INFO_KEYS + kp) THEN hot = kp + 1
	END IF
	END

wait_key:	PROCEDURE
	key = 0
	WHILE key = 0
		WAIT
		k = 0
		IF cont1.up THEN k = 1
		IF cont1.down THEN k = 2
		IF cont1.left THEN k = 3
		IF cont1.right THEN k = 4
		IF cont1.button THEN k = 5
		IF cont1.button2 THEN k = 6
		IF k THEN idle = 0
		IF k = 0 THEN
			held = 0 : last_k = 0
			' the cursor has come to rest: describe what it is on
			IF detail THEN
				IF idle < 8 THEN idle = idle + 1
				IF idle = 8 AND detail_for <> sel THEN GOSUB show_detail
			END IF
		ELSEIF k <> last_k THEN
			last_k = k : held = 0 : key = k
		ELSE
			held = held + 1
			IF held > 24 AND k < 3 THEN held = 20 : key = k
		END IF
		IF PEEK(#INFO_USB) <> usb_shown THEN GOSUB draw_usb
		' the firmware lists the directory again when the PC changes it
		IF key = 0 AND PEEK(#INFO_SEQ) <> seen_seq THEN key = 7
		IF key = 0 AND asking = 0 THEN	' (a number key is no answer, and may be what is being asked about)
			GOSUB check_hot
			IF hot THEN key = 8
		END IF
	WEND
	IF key < 7 THEN SOUND 0,120,6 : WAIT : SOUND 0,,0
	END

	' ------------------------------------------------------------------
	' Text screen. A row is put together in lin() (characters) and, with 80
	' columns, att() (a colour per character), then copied to the VDP in one go.
	' ------------------------------------------------------------------
	' A game must find the PICO9918 locked, as at power on: locked is what
	' runs its V9938 base, and the console does not reset the VDP. Back in
	' the menu (the game did not start), menu_back unlocks it and redraws.
vdp_relock:	PROCEDURE
	IF pico_ver THEN
		VDP(50) = $00		' no colour per character
		VDP(0) = $00		' 40 columns, 24 rows
		VDP(57) = $00		' any other value than the unlock locks it
	END IF
	END

menu_back:	PROCEDURE
	IF pico_ver THEN
		GOSUB text_init
		GOSUB draw_frame
		GOSUB draw_page
		VDP(1) = $F0
	END IF
	END

text_init:	PROCEDURE
	IF pico_ver THEN VDP(57) = $1C : VDP(57) = $1C	' unlocked for 80 columns
	MODE 0			' loads the font into the pattern table
	SCREEN DISABLE
	' characters 128-255: the same glyphs reversed (the highlight when there
	' is only one colour pair for the whole screen)
	DEFINE VRAM $0008, 112, box_glyphs
	IF vdp_type = VDP_TMS THEN
		FOR #t = $0000 TO $03FF
			VPOKE #t + $0400, VPEEK(#t) XOR $FF
		NEXT #t
	END IF
	rows = 24 : detail = 0
	IF vdp_type = VDP_TMS THEN
		cols = 40 : #cols = 40 : name_w = 27 : size_x = 31 : type_x = 0
		VDP(0) = $00
	ELSE
		cols = 80 : #cols = 80 : name_w = 48 : size_x = 55 : type_x = 65
		IF rows48 THEN
			rows = 48
			VDP(0) = $0C	' 80 columns, twice the rows
		ELSE
			VDP(0) = $04	' 80 columns
		END IF
		VDP(50) = $02		' a colour per character position
		VDP(3) = $80		' ...kept at $2000
	END IF
	list_rows = rows - 5
	IF rows = 48 THEN list_rows = 39 : detail = 1	' room for the details panel
	VDP(2) = $02			' name table at $0800
	VDP(4) = $00			' patterns at $0000
	VDP(7) = ATTR_TEXT
	VDP(1) = $B0			' text mode; the display comes on once it is drawn
	END

line_fill:	PROCEDURE
	FOR i = 0 TO cols - 1
		lin(i) = c
	NEXT i
	END

	' zero terminated string at #src into the row at col; col moves on
line_str:	PROCEDURE
	WHILE PEEK(#src)
		lin(col) = PEEK(#src)
		#src = #src + 1 : col = col + 1
	WEND
	END

	' n characters from memory at #src into the row at col; col moves on
line_mem:	PROCEDURE
	FOR i = 0 TO n - 1
		c = PEEK(#src + i)
		IF c < 32 OR c > 126 THEN c = 32
		lin(col) = c
		col = col + 1
	NEXT i
	END

	' the window's side borders into the row (bar = scroll bar character)
line_sides:	PROCEDURE
	lin(0) = BOX_V : lin(cols - 1) = bar
	END

	' show the row at row: colour attr, or with 40 columns reversed if inv
line_out:	PROCEDURE
	#va = row * #cols
	IF cols = 80 THEN
		FOR i = 0 TO 79 : att(i) = attr : NEXT i
		DEFINE VRAM #va + #ATTRTAB, 80, VARPTR att(0)
	ELSEIF inv THEN
		FOR i = 0 TO 39 : lin(i) = lin(i) OR 128 : NEXT i
	END IF
	DEFINE VRAM #va + #NAMETAB, cols, VARPTR lin(0)
	END

	' the same for a row inside the window: the borders keep their colour
line_out_in:	PROCEDURE
	#va = row * #cols
	IF cols = 80 THEN
		FOR i = 1 TO 78 : att(i) = attr : NEXT i
		att(0) = ATTR_FRAME : att(79) = ATTR_FRAME
		IF icon THEN att(1) = icon : att(2) = icon
		DEFINE VRAM #va + #ATTRTAB, 80, VARPTR att(0)
	ELSEIF inv THEN
		FOR i = 1 TO 38 : lin(i) = lin(i) OR 128 : NEXT i
	END IF
	DEFINE VRAM #va + #NAMETAB, cols, VARPTR lin(0)
	END

	' one list entry (e), highlighted if hl
draw_entry:	PROCEDURE
	c = 32 : GOSUB line_fill
	#ent = #ENTRIES + e * ENT_LEN
	flags = PEEK(#ent)
	col = 3 : #src = #ent + ENT_NAME : n = name_w : GOSUB line_mem
	col = size_x : #src = #ent + ENT_SIZE : n = 6 : GOSUB line_mem
	IF type_x THEN col = type_x : #src = #ent + ENT_TYPE : n = 8 : GOSUB line_mem
	attr = ATTR_TEXT
	IF flags AND ENT_DIR THEN attr = ATTR_DIR : lin(1) = BOX_FOLDER : lin(2) = BOX_FOLDER + 1
	IF flags AND ENT_BIG THEN attr = ATTR_DIM
	IF sms THEN
		IF flags AND ENT_SMS THEN attr = ATTR_DIM
	END IF
	icon = 0
	IF hl THEN
		attr = ATTR_SEL
		IF flags AND ENT_DIR THEN icon = ATTR_SELDIR	' the folder keeps its colour under the bar
	END IF
	inv = hl
	GOSUB entry_bar
	row = LIST_TOP + e
	GOSUB line_sides
	GOSUB line_out_in
	icon = 0
	END

	' bar = what the scroll bar shows beside entry e
entry_bar:	PROCEDURE
	bar = BOX_V			' it all fits: no scroll bar
	IF total > list_rows THEN
		bar = BOX_TRACK
		IF e >= thumb0 AND e <= thumb1 THEN bar = BOX_THUMB
	END IF
	END

move_sel:	PROCEDURE
	e = old : hl = 0 : GOSUB draw_entry
	e = sel : hl = 1 : GOSUB draw_entry
	END

	' everything that does not change from page to page
draw_frame:	PROCEDURE
	' title bar
	c = 32 : GOSUB line_fill
	col = 2 : #src = VARPTR hdr_name(0) : GOSUB line_str
	IF cols = 80 THEN
		col = 60 : #src = VARPTR hdr_fw(0) : GOSUB line_str
		#src = #INFO_VER : n = 10 : GOSUB line_mem
	ELSE
		col = 29 : #src = #INFO_VER : n = 10 : GOSUB line_mem
	END IF
	row = 0 : attr = ATTR_BAR : inv = 128 : GOSUB line_out
	GOSUB draw_usb
	' column titles
	c = 32 : GOSUB line_fill
	col = 3 : #src = VARPTR col_name(0) : GOSUB line_str
	col = size_x + 2 : #src = VARPTR col_size(0) : GOSUB line_str
	IF type_x THEN col = type_x : #src = VARPTR col_type(0) : GOSUB line_str
	bar = BOX_V : GOSUB line_sides
	row = 2 : attr = ATTR_HEAD : inv = 0 : GOSUB line_out_in
	' details panel: a line across, then three rows the cartridge fills in
	IF detail THEN
		c = BOX_SEP : GOSUB line_fill
		bar = BOX_V : GOSUB line_sides
		row = LIST_TOP + list_rows : attr = ATTR_FRAME : inv = 0 : GOSUB line_out_in
		c = 32 : GOSUB line_fill
		GOSUB line_sides
		FOR row = LIST_TOP + list_rows + 1 TO LIST_TOP + list_rows + 3
			attr = ATTR_TEXT : GOSUB line_out_in
		NEXT row
	END IF
	' status bar
	GOSUB draw_status
	END

	' ask the cartridge about the selection and show what it says
show_detail:	PROCEDURE
	detail_for = sel
	IF count = 0 THEN RETURN
	POKE #SELECT, sel + 1
	cmd = CMD_DETAIL : GOSUB do_cmd
	seen_seq = PEEK(#INFO_SEQ)
	DEFINE VRAM #NAMETAB + (LIST_TOP + 40) * 80, 240, detail_chars
	END

	' the USB symbol in the title bar while a PC is connected
draw_usb:	PROCEDURE
	usb_shown = PEEK(#INFO_USB)
	#va = #NAMETAB + cols / 2 - 4
	ui = 0
	IF cols = 40 THEN ui = 128
	IF usb_shown THEN
		VPOKE #va, BOX_USB + ui : VPOKE #va + 1, BOX_USB + 1 + ui : VPOKE #va + 2, BOX_USB + 2 + ui
		VPOKE #va + 4, "U" + ui : VPOKE #va + 5, "S" + ui : VPOKE #va + 6, "B" + ui
	ELSE
		FOR i = 0 TO 6 : VPOKE #va + i, 32 + ui : NEXT i
	END IF
	END

draw_status:	PROCEDURE
	c = 32 : GOSUB line_fill
	IF cols = 80 THEN
		col = 1 : #src = VARPTR foot_80(0) : GOSUB line_str
		IF vdp_type = VDP_PICO THEN
			col = 66 : #src = VARPTR vdp_pico(0) : GOSUB line_str
			IF pico_ver THEN
				lin(75) = "v" : lin(76) = 48 + pico_ver / 16 : lin(77) = "." : lin(78) = 48 + (pico_ver AND 15)
			END IF
		ELSE
			col = 75 : #src = VARPTR vdp_f18a(0) : GOSUB line_str
		END IF
	ELSE
		col = 1 : #src = VARPTR foot_40(0) : GOSUB line_str
	END IF
	row = rows - 1 : attr = ATTR_STAT : inv = 128 : GOSUB line_out
	END

draw_page:	PROCEDURE
	seen_seq = PEEK(#INFO_SEQ)
	count = PEEK(#INFO_N)
	IF count > list_rows THEN count = list_rows
	' top border, with the directory in it
	c = BOX_H : GOSUB line_fill
	lin(0) = BOX_TL : lin(cols - 1) = BOX_TR
	n = 0
	WHILE PEEK(#INFO_PATH + n) <> 0 AND n < name_w : n = n + 1 : WEND
	col = (cols - n - 2) / 2
	lin(col) = 32 : col = col + 1
	#src = #INFO_PATH : GOSUB line_mem
	lin(col) = 32
	row = 1 : attr = ATTR_FRAME : inv = 0 : GOSUB line_out
	' scroll bar: where this page is in the directory
	total = PEEK(#INFO_TOTAL)
	thumb0 = 0 : thumb1 = list_rows - 1
	IF total > list_rows THEN
		#t = PEEK(#INFO_PAGE) * list_rows
		thumb0 = #t * list_rows / total
		thumb1 = thumb0 + list_rows * list_rows / total
	END IF
	' entries: with 80 columns the cartridge has them ready drawn
	IF cols = 80 THEN
		#t = list_rows * 80
		DEFINE VRAM #NAMETAB + LIST_TOP * 80, #t, list_chars
		DEFINE VRAM #ATTRTAB + LIST_TOP * 80, #t, list_attrs
		IF count > 0 THEN e = sel : hl = 1 : GOSUB draw_entry
	END IF
	FOR e = 0 TO list_rows - 1
		IF cols = 80 THEN
			' (done)
		ELSEIF e < count THEN
			hl = (e = sel) : GOSUB draw_entry
		ELSE
			c = 32 : GOSUB line_fill
			IF count = 0 AND e = 1 THEN
				col = 2
				IF have_fw THEN #src = VARPTR msg_empty(0) ELSE #src = VARPTR msg_nofw(0)
				GOSUB line_str
			END IF
			GOSUB entry_bar : GOSUB line_sides
			row = LIST_TOP + e : attr = ATTR_TEXT : inv = 0 : GOSUB line_out_in
		END IF
	NEXT e
	' anything between the list and the bottom border
	IF detail = 0 AND LIST_TOP + list_rows < rows - 2 THEN
		FOR row = LIST_TOP + list_rows TO rows - 3
			c = 32 : GOSUB line_fill
			bar = BOX_V : GOSUB line_sides
			attr = ATTR_TEXT : inv = 0 : GOSUB line_out_in
		NEXT row
	END IF
	' bottom border, with the page in it
	c = BOX_H : GOSUB line_fill
	lin(0) = BOX_BL : lin(cols - 1) = BOX_BR
	IF cols = 80 THEN
		lin(2) = 32 : col = 3
		n = 0
		WHILE PEEK(#INFO_SUM + n) <> 0 AND n < 32 : n = n + 1 : WEND
		#src = #INFO_SUM : GOSUB line_mem
		lin(col) = 32
	END IF
	col = cols - 16
	lin(col) = 32 : col = col + 1
	#src = VARPTR msg_page(0) : GOSUB line_str
	FOR i = 0 TO 5
		c = PEEK(#INFO_PGTX + i)
		IF c > 32 THEN lin(col) = c : col = col + 1
	NEXT i
	lin(col) = 32
	row = rows - 2 : attr = ATTR_FRAME : inv = 0 : GOSUB line_out
	GOSUB draw_status
	detail_for = 255		' the panel is out of date
	idle = 0
	END

	' ------------------------------------------------------------------
	' VDP detection: sets vdp_type. On a PICO9918 it also puts every
	' register and the palette back to their power-on values, in case a
	' game left it in an enhanced mode or with its own colours.
	' ------------------------------------------------------------------
vdp_detect:	PROCEDURE
	VDP(1) = $82			' blank, interrupt off
	VDP(57) = $00			' ends a V9938 hybrid session, which takes the unlock writes as its own
	VDP(57) = $1C			' unlock F18A mode...
	VDP(57) = $1C			' ...takes two writes
	VDP(50) = $C0			' first: whatever a game left behind, registers and palette as at power on
	FOR #t = 0 TO 4000 : NEXT #t
	VDP(1) = $82
	VDP(57) = $1C
	VDP(57) = $1C
	VDP(15) = 1			' status register 1: identity
	c = USR RDVST			' (on a real 9918 this read clears the flags that could fake it)
	c = USR RDVST
	vdp_type = VDP_TMS : pico_ver = 0 : rows48 = 0 : sms = SMS_NONE
	IF (c AND $E8) = $E8 THEN
		vdp_type = VDP_PICO
	ELSEIF (c AND $E0) = $E0 THEN
		vdp_type = VDP_F18A
	END IF
	IF vdp_type = VDP_PICO THEN
		GOSUB pico_config
		pico_ver = c
		rows48 = (pico_ver >= $11)	' twice the rows came with 1.1
		VDP(15) = 0
		VDP(50) = $C0		' reset all registers and, with bit 6, the palette (this locks it again)
		FOR #t = 0 TO 4000 : NEXT #t
		VDP(57) = $1C
		VDP(57) = $1C
	ELSEIF vdp_type = VDP_TMS THEN
		' a PICO9918 set to block F18A mode passes for a TMS9918A, unless asked
		' with a key. It stays one here, but it can still be a Master System's
		VDP(57) = $99
		VDP(57) = $1C
		VDP(57) = $1C
		VDP(15) = 1
		c = USR RDVST
		c = USR RDVST
		IF (c AND $E8) = $E8 THEN GOSUB pico_config
		VDP(15) = 0
		VDP(57) = $00
		VDP(1) = $82
	END IF
	VDP(15) = 0			' back to status register 0 (register 7 on a 9918)
	c = USR RDVST
	END

	' (an unlocked PICO9918) c = its firmware version, and sms
pico_config:	PROCEDURE
	VDP(15) = 12
	VDP(58) = CONF_VERSION
	v = USR RDVST
	sms = SMS_OLD
	IF v >= $20 THEN		' (older firmware can show what a later one left there)
		VDP(58) = CONF_CAPS
		c = USR RDVST
		IF c <> $FF THEN
			IF c AND CAP_SMS THEN
				sms = SMS_BASE
				VDP(58) = CONF_BASE
				c = USR RDVST
				IF c = BASE_SMS THEN sms = SMS_OK
			END IF
		END IF
	END IF
	c = v
	END

title_center:	PROCEDURE
	tn = 0
	WHILE PEEK(#src + tn) : tn = tn + 1 : WEND
	tx = (32 - tn) / 2
	GOSUB title_mem
	END

	' tn characters from #src at (tx, ty), colour tcol; tx moves on
title_mem:	PROCEDURE
	FOR i = 0 TO tn - 1
		c = PEEK(#src + i)
		IF c < 32 OR c > 126 THEN c = 32
		#va = (ty * 32 + tx) * 8
		#g = VARPTR title_font((c - 32) * 8)
		FOR j = 0 TO 7
			VPOKE #va + j, PEEK(#g + j)
			VPOKE #va + j + $2000, tcol
		NEXT j
		tx = tx + 1
	NEXT i
	END

jingle:	PROCEDURE
	FOR i = 1 TO 2
		IF i = 1 THEN #c = 477 ELSE #c = 239
		SOUND 0,#c,11
		SOUND 1,(#c+1)/2,5
		SOUND 2,#c*2,8
		FOR j = 1 TO 12 : WAIT : NEXT j
	NEXT i
	SOUND 0,,0
	SOUND 1,,0
	SOUND 2,,0
	END

hdr_name:	DATA BYTE "SD-1000-VR",0
hdr_fw:	DATA BYTE "Firmware ",0
col_name:	DATA BYTE "Name",0
col_size:	DATA BYTE "Size",0
col_type:	DATA BYTE "Type",0
msg_loading:	DATA BYTE "Loading ",0
msg_empty:	DATA BYTE "(no ROMs here)",0
msg_nofw:	DATA BYTE "No answer from the cartridge",0
msg_page:	DATA BYTE "Page ",0
foot_80:	DATA BYTE "<Up/Down=Select>  <Left/Right=Page>  <Button=Run/Open>",0
foot_sms:	DATA BYTE "<Button=Run anyway>  <Up/Down=Back>",0
foot_40:	DATA BYTE "<L/R=Page>  <Button=Run/Open>",0
vdp_pico:	DATA BYTE "PICO9918",0
vdp_f18a:	DATA BYTE "F18A",0

	' characters 1-14: window borders, scroll bar, USB plug (6 pixels wide)
box_glyphs:
	DATA BYTE $00,$00,$FC,$00,$FC,$00,$00,$00	' 1 horizontal
	DATA BYTE $50,$50,$50,$50,$50,$50,$50,$50	' 2 vertical
	DATA BYTE $00,$00,$7C,$40,$5C,$50,$50,$50	' 3 top left
	DATA BYTE $00,$00,$F0,$10,$D0,$50,$50,$50	' 4 top right
	DATA BYTE $50,$50,$5C,$40,$7C,$00,$00,$00	' 5 bottom left
	DATA BYTE $50,$50,$D0,$10,$F0,$00,$00,$00	' 6 bottom right
	DATA BYTE $A8,$54,$A8,$54,$A8,$54,$A8,$54	' 7 scroll bar
	DATA BYTE $FC,$FC,$FC,$FC,$FC,$FC,$FC,$FC	' 8 scroll bar thumb
	DATA BYTE $00,$00,$00,$60,$FC,$60,$00,$00	' 9 USB symbol: root
	DATA BYTE $0C,$1C,$20,$40,$FC,$08,$04,$00	' 10 its two branches
	DATA BYTE $00,$00,$00,$30,$FC,$30,$C0,$C0	' 11 arrow head
	DATA BYTE $00,$00,$00,$FC,$00,$00,$00,$00	' 12 thin line
	DATA BYTE $00,$78,$FC,$FC,$FC,$FC,$FC,$00	' 13 folder, left half
	DATA BYTE $00,$00,$F0,$F0,$F0,$F0,$F0,$00	' 14 its right half

	' the list area as drawn by the cartridge (see render_list in sega_cart.c)
	ASM cvb_LIST_CHARS: EQU $8000
	ASM cvb_LIST_ATTRS: EQU $9000
	ASM cvb_DETAIL_CHARS: EQU $9D00

title_pico:	DATA BYTE "PICO9918 detected",0
title_f18a:	DATA BYTE "F18A detected",0

	include "title.bas"
