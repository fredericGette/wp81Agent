#pragma once

// Common includes. This project is plain C++ (no C++/CX): WinRT is used through
// the ABI headers and the Windows Runtime C++ Template Library (WRL).

#include <windows.h>

#include <wrl.h>
#include <wrl/client.h>
#include <wrl/event.h>
#include <wrl/wrappers/corewrappers.h>

#include <windows.foundation.h>
#include <windows.applicationmodel.h>
#include <windows.applicationmodel.core.h>
#include <windows.applicationmodel.activation.h>
#include <windows.ui.core.h>
#include <windows.graphics.display.h>
#include <windows.storage.h>

#include <d3d11_2.h>
#include <d2d1_2.h>
#include <d2d1effects_1.h>
#include <dwrite_2.h>
#include <wincodec.h>
#include <DirectXColors.h>
#include <DirectXMath.h>

#include <stdint.h>
#include <math.h>
#include <memory>
#include <string>
#include <vector>
