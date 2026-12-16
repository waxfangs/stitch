# The small part of FFmpeg STITCH needs: reading videos (MP4/MOV/MKV/AVI/TS; only one
# picture is decoded, for the still, as the video is copied as it is), decoding sounds (WAV, AIFF, MP3,
# M4A/AAC, ALAC, FLAC, OGG/Opus) and writing MP4 with AAC sound.
# Used by the build (trimui/build-ffmpeg.sh) and the tests. Pass extra flags after it.
FF_CONFIG="--disable-everything --disable-autodetect --disable-programs --disable-doc --disable-network
 --disable-avdevice --disable-avfilter --disable-postproc --disable-debug
 --enable-static --disable-shared --enable-pic
 --enable-avcodec --enable-avformat --enable-avutil --enable-swresample --enable-swscale
 --enable-protocol=file
 --enable-demuxer=mov,matroska,avi,mpegps,mpegts,m4v,h264,hevc,wav,aiff,mp3,flac,aac,ogg
 --enable-decoder=pcm_s16le,pcm_s16be,pcm_s24le,pcm_s24be,pcm_s32le,pcm_s32be,pcm_f32le,pcm_f32be,pcm_f64le,pcm_u8,pcm_alaw,pcm_mulaw,mp3float,mp3,aac,alac,flac,vorbis,opus,h264,hevc,mpeg4,h263,mjpeg,mpeg1video,mpeg2video,vp8,vp9,prores
 --enable-parser=h264,hevc,mpeg4video,mpegvideo,mjpeg,vp8,vp9,aac,mpegaudio,flac,vorbis,opus
 --enable-encoder=aac
 --enable-muxer=mp4"
