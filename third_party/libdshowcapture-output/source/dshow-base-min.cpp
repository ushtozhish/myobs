/* MyOBS: the one function of libdshowcapture's dshow-base.cpp that the output filter needs
 * (the rest of dshow-base.cpp is device capture, not used by a virtual camera). Same code, LGPL-2.1+. */
#include "dshow-base.hpp"

namespace DShow {

wstring ConvertHRToEnglish(HRESULT hr)
{
	LPWSTR buffer = NULL;
	wstring str;

	FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, hr,
		       MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), (LPWSTR)&buffer, 0, NULL);

	if (buffer) {
		str = buffer;
		LocalFree(buffer);
	}

	return str;
}

}; /* namespace DShow */
