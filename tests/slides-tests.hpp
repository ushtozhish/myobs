/* Presentations (core/slides): which files count as one, the PDF's name follows the version, the converters
 * found; with LibreOffice on the runner a real two-slide presentation (red, blue) made into a PDF and shown
 * by the «PDF» input page by page.
 *
 * Included by myobs-tests.cpp inside its anonymous namespace after pdf-tests.hpp (uses Check, pdftest). */
namespace slidestest {

/* a flat OpenDocument presentation (one XML file): two pages, each a full-page rectangle */
std::string MakeFlatOdp()
{
	return R"(<?xml version="1.0" encoding="UTF-8"?>
<office:document xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0"
 xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0"
 xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0"
 xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0"
 xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0"
 xmlns:presentation="urn:oasis:names:tc:opendocument:xmlns:presentation:1.0"
 office:version="1.3" office:mimetype="application/vnd.oasis.opendocument.presentation">
 <office:styles/>
 <office:automatic-styles>
  <style:page-layout style:name="pm1"><style:page-layout-properties fo:page-width="28cm" fo:page-height="15.75cm" fo:margin-top="0cm" fo:margin-bottom="0cm" fo:margin-left="0cm" fo:margin-right="0cm" style:print-orientation="landscape"/></style:page-layout>
  <style:style style:name="red" style:family="graphic"><style:graphic-properties draw:fill="solid" draw:fill-color="#ff0000" draw:stroke="none"/></style:style>
  <style:style style:name="blue" style:family="graphic"><style:graphic-properties draw:fill="solid" draw:fill-color="#0000ff" draw:stroke="none"/></style:style>
 </office:automatic-styles>
 <office:master-styles><style:master-page style:name="Default" style:page-layout-name="pm1"/></office:master-styles>
 <office:body><office:presentation>
  <draw:page draw:name="one" draw:master-page-name="Default"><draw:rect draw:style-name="red" svg:x="0cm" svg:y="0cm" svg:width="28cm" svg:height="15.75cm"/></draw:page>
  <draw:page draw:name="two" draw:master-page-name="Default"><draw:rect draw:style-name="blue" svg:x="0cm" svg:y="0cm" svg:width="28cm" svg:height="15.75cm"/></draw:page>
 </office:presentation></office:body>
</office:document>
)";
}

void Run()
{
	using namespace myobs::slides;
	Check(IsPresentation("talk.PPTX") && IsPresentation("old.ppt") && IsPresentation("free.odp") && IsPresentation("show.ppsx") &&
		      !IsPresentation("doc.pdf") && !IsPresentation("pptx") && !IsPresentation("a.pptx.txt"),
	      "slides: presentations by their extension (pptx, ppt, odp, ppsx; not pdf, not a name without extension)");

	char *dir = os_get_executable_path_ptr("");
	const std::string base = dir ? dir : "";
	bfree(dir);
	const std::string deck = base + "slides-test.fodp";
	{
		const std::string xml = MakeFlatOdp();
		FILE *f = os_fopen(deck.c_str(), "wb");
		if (f) {
			fwrite(xml.data(), 1, xml.size(), f);
			fclose(f);
		}
	}
	const std::string c1 = CachedPdf(base + "slides-cache", deck);
	std::this_thread::sleep_for(std::chrono::milliseconds(1100));
	{ /* saved again: another time - another PDF name, so the old one is never shown for the new version */
		FILE *f = os_fopen(deck.c_str(), "ab");
		if (f) {
			fputs("\n", f);
			fclose(f);
		}
	}
	const std::string c2 = CachedPdf(base + "slides-cache", deck);
	Check(c1 != c2 && c1.find("slides-test-") != std::string::npos && c1.size() > 4 && c1.substr(c1.size() - 4) == ".pdf",
	      "slides: the PDF's name follows the presentation's version (" + c1.substr(c1.find_last_of("/\\") + 1) + ")");

	const Converters cv = Find();
	std::printf("  converters: PowerPoint %s, LibreOffice %s\n", cv.powerPoint ? "yes" : "no",
		    cv.libreOffice.empty() ? "no" : cv.libreOffice.c_str());
	if (cv.libreOffice.empty()) {
		std::printf("  LibreOffice is not on this runner: the conversion is not checked here\n");
		os_unlink(deck.c_str());
		return;
	}
	const std::string pdf = base + "slides-test.pdf";
	os_unlink(pdf.c_str());
	const uint64_t t0 = os_gettime_ns();
	const Result r = Convert(deck, pdf, 240000, true);
	std::printf("  LibreOffice: %.1f s, %s\n", (os_gettime_ns() - t0) / 1e9, r.ok ? "ok" : r.error.c_str());
	Check(r.ok && r.used == Converter::LibreOffice && os_file_exists(pdf.c_str()), "slides: LibreOffice turns the presentation into a PDF (" + r.error + ")");
	if (r.ok) {
		obs_data_t *st = obs_data_create();
		obs_data_set_string(st, "file", pdf.c_str());
		obs_source_t *src = obs_source_create_private("myobs_pdf", "slides test", st);
		obs_data_release(st);
		obs_source_set_async_unbuffered(src, true);
		obs_source_inc_showing(src);
		Check(pdftest::Middle(src, 'r') == 'r', "slides: slide 1 shown by the PDF input (red)");
		const pdftest::Info in = pdftest::GetInfo(src);
		Check(in.count == 2, "slides: two slides, two pages (" + std::to_string(in.count) + ")");
		pdftest::Call(src, "pdf_step", "delta", 1);
		Check(pdftest::Middle(src, 'b') == 'b', "slides: slide 2 (blue)");
		obs_source_dec_showing(src);
		obs_source_release(src);
	}
	os_unlink(pdf.c_str());
	os_unlink(deck.c_str());
}

} // namespace slidestest
