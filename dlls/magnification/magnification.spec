@ stub MagSetFullscreenUseBitmapSmoothing
@ stub MagSetLensUseBitmapSmoothing
@ stub MagGetColorEffect
@ stub MagGetFullscreenColorEffect
@ stub MagGetFullscreenTransform
@ stub MagGetImageScalingCallback
@ stub MagGetInputTransform
@ stub MagGetWindowFilterList
@ stdcall MagGetWindowSource(long ptr)
@ stdcall MagGetWindowTransform(long ptr)
@ stdcall MagInitialize()
@ stub MagSetColorEffect
@ stub MagSetFullscreenColorEffect
@ stub MagSetFullscreenTransform
@ stub MagSetImageScalingCallback
@ stub MagSetInputTransform
@ stub MagSetWindowFilterList
@ stdcall -arch=win32 MagSetWindowSource(long long long long long)
@ stdcall -arch=win64 MagSetWindowSource(long ptr)
@ stdcall MagSetWindowTransform(long ptr)
@ stub MagShowSystemCursor
@ stdcall MagUninitialize()
