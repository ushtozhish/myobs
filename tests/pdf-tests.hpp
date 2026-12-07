/* The «PDF» input (plugins/myobs-pdf, PDFium): a document of three pages written here (red, green, blue,
 * 16:9), the page drawn on the picture, turned forward and back by the procedures the tile and the pdf/*
 * commands use, clamped at the ends, the page kept in the settings, a broken file reported.
 *
 * Included by myobs-tests.cpp inside its anonymous namespace (uses Check, ReadSource, kW, kH). */
namespace pdftest {

/* a small PDF: one page per colour, each a full-page rectangle of that colour; the cross-reference table
 * with real byte offsets */
std::string MakePdf(const std::vector<const char *> &rgb)
{
	std::vector<std::string> objs;
	const int n = (int)rgb.size();
	std::string kids;
	for (int i = 0; i < n; i++)
		kids += std::to_string(3 + i * 2) + " 0 R ";
	objs.push_back("<< /Type /Catalog /Pages 2 0 R >>");
	objs.push_back("<< /Type /Pages /Kids [" + kids + "] /Count " + std::to_string(n) + " >>");
	for (int i = 0; i < n; i++) {
		const std::string content = std::string(rgb[i]) + " rg 0 0 640 360 re f";
		objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 640 360] /Contents " + std::to_string(4 + i * 2) + " 0 R >>");
		objs.push_back("<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content + "\nendstream");
	}
	std::string pdf = "%PDF-1.4\n";
	std::vector<size_t> offsets;
	for (size_t i = 0; i < objs.size(); i++) {
		offsets.push_back(pdf.size());
		pdf += std::to_string(i + 1) + " 0 obj\n" + objs[i] + "\nendobj\n";
	}
	const size_t xref = pdf.size();
	pdf += "xref\n0 " + std::to_string(objs.size() + 1) + "\n0000000000 65535 f \n";
	for (size_t o : offsets) {
		char line[32];
		std::snprintf(line, sizeof(line), "%010zu 00000 n \n", o);
		pdf += line;
	}
	pdf += "trailer\n<< /Size " + std::to_string(objs.size() + 1) + " /Root 1 0 R >>\nstartxref\n" + std::to_string(xref) + "\n%%EOF\n";
	return pdf;
}

struct Info {
	int page = 0, count = 0;
	std::string error;
};

Info GetInfo(obs_source_t *s)
{
	Info r;
	calldata_t cd = {};
	if (proc_handler_call(obs_source_get_proc_handler(s), "pdf_info", &cd)) {
		r.page = (int)calldata_int(&cd, "page");
		r.count = (int)calldata_int(&cd, "count");
		const char *e = calldata_string(&cd, "error");
		r.error = e ? e : "";
	}
	calldata_free(&cd);
	return r;
}

void Call(obs_source_t *s, const char *proc, const char *arg, int v)
{
	calldata_t cd = {};
	calldata_set_int(&cd, arg, v);
	proc_handler_call(obs_source_get_proc_handler(s), proc, &cd);
	calldata_free(&cd);
}

/* the colour in the middle of the picture: 'r', 'g', 'b', '-' (nothing / something else); waits up to 4 s for `want` */
char Middle(obs_source_t *s, char want)
{
	char got = '-';
	for (int i = 0; i < 80; i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		uint32_t stride = 0;
		const std::vector<uint8_t> img = ReadSource(s, kW, kH, stride);
		if (img.empty())
			continue;
		const uint8_t *p = img.data() + (size_t)(kH / 2) * stride + (size_t)(kW / 2) * 4;
		got = p[3] < 200 ? '-' : p[0] > 200 && p[1] < 60 && p[2] < 60 ? 'r' : p[1] > 200 && p[0] < 60 && p[2] < 60 ? 'g'
			: p[2] > 200 && p[0] < 60 && p[1] < 60 ? 'b' : '-';
		if (got == want)
			break;
	}
	return got;
}

void Run()
{
	if (!obs_source_get_display_name("myobs_pdf")) {
		Check(false, "PDF input registered (myobs_pdf)");
		return;
	}
	char *dir = os_get_executable_path_ptr("");
	const std::string path = std::string(dir ? dir : "") + "pdf-test.pdf";
	const std::string broken = std::string(dir ? dir : "") + "pdf-broken.pdf";
	bfree(dir);
	{
		const std::string pdf = MakePdf({"1 0 0", "0 1 0", "0 0 1"});
		FILE *f = os_fopen(path.c_str(), "wb");
		if (f) {
			fwrite(pdf.data(), 1, pdf.size(), f);
			fclose(f);
		}
		FILE *b = os_fopen(broken.c_str(), "wb");
		if (b) {
			fputs("not a pdf at all", b);
			fclose(b);
		}
	}
	obs_data_t *st = obs_data_create();
	obs_data_set_string(st, "file", path.c_str());
	obs_source_t *src = obs_source_create_private("myobs_pdf", "PDF test", st);
	obs_data_release(st);
	obs_source_set_async_unbuffered(src, true);
	obs_source_inc_showing(src);

	Check(Middle(src, 'r') == 'r', "PDF: page 1 drawn on the picture (red)");
	Info in = GetInfo(src);
	Check(in.count == 3 && in.page == 1, "PDF: 3 pages, on page 1 (" + std::to_string(in.page) + " / " + std::to_string(in.count) + ")");
	Call(src, "pdf_step", "delta", 1);
	Check(Middle(src, 'g') == 'g' && GetInfo(src).page == 2, "PDF: next page (green, 2 / 3)");
	Call(src, "pdf_page", "page", 3);
	Check(Middle(src, 'b') == 'b' && GetInfo(src).page == 3, "PDF: to page 3 (blue)");
	Call(src, "pdf_step", "delta", 5);
	Check(GetInfo(src).page == 3 && Middle(src, 'b') == 'b', "PDF: past the last page it stays on the last");
	Call(src, "pdf_step", "delta", -1);
	Check(Middle(src, 'g') == 'g', "PDF: previous page (green)");
	{
		obs_data_t *s = obs_source_get_settings(src);
		Check(obs_data_get_int(s, "page") == 2, "PDF: the shown page is kept in the settings (a saved show opens on it)");
		obs_data_release(s);
	}
	Call(src, "pdf_page", "page", 0);
	Check(Middle(src, 'r') == 'r' && GetInfo(src).page == 1, "PDF: before the first page it stays on the first");
	{ /* not a PDF: no picture, the error told */
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "file", broken.c_str());
		obs_source_update(src, s);
		obs_data_release(s);
		Info b;
		for (int i = 0; i < 40 && b.error.empty(); i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			b = GetInfo(src);
		}
		Check(b.count == 0 && !b.error.empty(), "PDF: a broken file - no pages, the error told (" + b.error + ")");
	}
	obs_source_dec_showing(src);
	obs_source_release(src);
	os_unlink(path.c_str());
	os_unlink(broken.c_str());
}

} // namespace pdftest
