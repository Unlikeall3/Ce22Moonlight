Если sources.coreelec.org недоступен из GitHub Actions: положите сюда
  codec.h, codec_type.h, codec_error.h, ... (заголовки amcodec, из sysroot CoreELEC или из пакета libamcodec)
  libamcodec.so (с приставки: /usr/lib/libamcodec.so)
и сделайте commit. Workflow возьмёт их отсюда.
