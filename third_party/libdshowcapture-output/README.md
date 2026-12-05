# libdshowcapture (output filter only)

The DirectShow source filter of the MyOBS virtual camera (plugins/myobs-vcam) is built on the output
filter of **libdshowcapture** by Lain Bailey / the OBS Project — the same one the OBS Studio virtual
camera uses.

- Source: https://github.com/obsproject/libdshowcapture, commit c13d4b7b0c66979396ba0a9060c9aafc15bb7b22
- Licence: GNU LGPL 2.1 or later (COPYING), compatible with MyOBS's GPL-3.0.
- Files taken unchanged: dshowcapture.hpp, source/output-filter.*, dshow-formats.*, dshow-media-type.*,
  log.*, dshow-base.hpp, ComPtr.hpp, CoTaskMemPtr.hpp.
- source/dshow-base-min.cpp: the one function of dshow-base.cpp the filter needs (ConvertHRToEnglish), copied.
