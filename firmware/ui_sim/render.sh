#!/bin/zsh
# Renders the puck's screens on the Mac into previews/ (a PNG per state, a sheet, a video).
#   render.sh          render everything
#   render.sh check    run the touch / timeout / screen-power tests instead
set -e
cd "${0:A:h}"
LV=../managed_components/lvgl__lvgl
B=build
mkdir -p $B/obj previews
FLAGS=(-O2 -w -DLV_CONF_SKIP -DLV_COLOR_DEPTH=16 -DLV_FONT_MONTSERRAT_14=1 -DLV_FONT_MONTSERRAT_20=1
       -DLV_FONT_MONTSERRAT_24=1 -DLV_FONT_MONTSERRAT_28=1 -DLV_MEM_SIZE=4194304 -I$LV -I$LV/src)
if [[ ! -f $B/liblvgl.a ]]; then
  i=0
  for f in $LV/src/**/*.c; do i=$((i+1)); print -r -- "$f $B/obj/$i.o"; done |
    xargs -P 8 -L 1 sh -c 'cc '"${FLAGS[*]}"' -c "$0" -o "$1"'
  ar rcs $B/liblvgl.a $B/obj/*.o
fi
cc $FLAGS -Ishim -I../main ui_sim.c ../main/ui.c ../main/pages.c ../main/character.c $B/liblvgl.a -lm -o $B/ui_sim
[[ $1 == check ]] && exec $B/ui_sim check
SC=(boot offline idle listening thinking speaking acting error confirm chats settings wifi password power)
RAW=(-loglevel error -y -f rawvideo -pix_fmt rgb565le -s 368x448 -r 30)
# grey outside the glass: a rectangle with rounded corners (radius 36)
IN_GLASS="lte(hypot(max(abs(X-183.5)-147.5,0),max(abs(Y-223.5)-187.5,0)),36)"
MASK="format=gbrp,geq=r='if($IN_GLASS,r(X,Y),28)':g='if($IN_GLASS,g(X,Y),30)':b='if($IN_GLASS,b(X,Y),34)'"
IN=()
for s in $SC; do
  $B/ui_sim $s ${SECS:-4} | ffmpeg $RAW -i - -vf "$MASK,pad=388:468:10:10:0x1c1e22" \
    -c:v libx264 -crf 10 -pix_fmt yuv444p $B/$s.mp4
  ffmpeg -loglevel error -y -ss 1.6 -i $B/$s.mp4 -frames:v 1 -vf crop=368:448:10:10 previews/$s.png
  [[ ${#IN} -lt 18 ]] && IN+=(-i $B/$s.mp4)
done
LAY="0_0|w0_0|w0+w0_0|0_h0|w0_h0|w0+w0_h0|0_h0+h0|w0_h0+h0|w0+w0_h0+h0"
ffmpeg -loglevel error -y $IN -filter_complex "xstack=inputs=9:layout=$LAY,scale=1080:-2" \
  -c:v libx264 -crf 18 -pix_fmt yuv420p -movflags +faststart previews/all-states.mp4
ffmpeg -loglevel error -y -ss 1.6 $IN -filter_complex "xstack=inputs=9:layout=$LAY" -frames:v 1 previews/all-states.png
ffmpeg -loglevel error -y -i previews/idle.png -i previews/speaking.png -i previews/offline.png -i previews/chats.png -i previews/settings.png \
  -i previews/error.png -filter_complex "[0]pad=iw+16:ih+16:8:8:0x1c1e22[a];[1]pad=iw+16:ih+16:8:8:0x1c1e22[b];[2]pad=iw+16:ih+16:8:8:0x1c1e22[c];[3]pad=iw+16:ih+16:8:8:0x1c1e22[d];[4]pad=iw+16:ih+16:8:8:0x1c1e22[e];[5]pad=iw+16:ih+16:8:8:0x1c1e22[f];[a][b][c][d][e][f]xstack=inputs=6:layout=0_0|w0_0|w0+w0_0|0_h0|w0_h0|w0+w0_h0" -frames:v 1 previews/new-pages.png
ls previews
