// tools/bench_api/bench_exiv2.cpp -- the in-process benchmark of libexiv2:
// ImageFactory::open and readMetadata per file, then the keys that
// correspond to the tags (the -K list of tools/bench_cli.sh) and the image
// size (bench_api.h).
#include "bench_api.h"

#include <exiv2/exiv2.hpp>

#include <string>

static volatile size_t g_sink;

static const char* const kExif[] = {
    "Exif.Photo.DateTimeOriginal", "Exif.Photo.OffsetTimeOriginal", "Exif.Image.Orientation",
    "Exif.Thumbnail.JPEGInterchangeFormat", "Exif.Thumbnail.JPEGInterchangeFormatLength",
};

static void put(FILE* dump, const char* path, const char* tag, const std::string& v, size_t& sum)
{
    sum += v.size();
    if (dump)
        bench_dump(dump, path, tag, v.data(), v.size());
}

static int read_one(void*, const char* path, FILE* dump)
{
    size_t sum = 0;
    try {
        auto image = Exiv2::ImageFactory::open(path);
        image->readMetadata();
        const Exiv2::ExifData& exif = image->exifData();
        for (const char* key : kExif) {
            auto it = exif.findKey(Exiv2::ExifKey(key));
            if (it != exif.end())
                put(dump, path, key, it->toString(), sum);
        }
        const Exiv2::XmpData& xmp = image->xmpData();
        auto x = xmp.findKey(Exiv2::XmpKey("Xmp.dc.subject"));
        if (x != xmp.end())
            put(dump, path, "Xmp.dc.subject", x->toString(), sum);
        std::string kw;
        for (const auto& d : image->iptcData())
            if (d.key() == "Iptc.Application2.Keywords")
                kw += (kw.empty() ? "" : ", ") + d.toString();
        if (!kw.empty())
            put(dump, path, "Iptc.Application2.Keywords", kw, sum);
        put(dump, path, "pixelWidth", std::to_string(image->pixelWidth()), sum);
        put(dump, path, "pixelHeight", std::to_string(image->pixelHeight()), sum);
    } catch (const std::exception&) {
        return 1;
    }
    g_sink += sum;
    return 0;
}

int main(int argc, char** argv)
{
    Exiv2::LogMsg::setLevel(Exiv2::LogMsg::mute);
    Exiv2::XmpParser::initialize();
    bench_ops ops;
    std::string version = Exiv2::versionString();
    ops.tool = "exiv2";
    ops.version = version.c_str();
    ops.ctx = nullptr;
    ops.read = read_one;
    int rc = bench_main(argc, argv, &ops);
    Exiv2::XmpParser::terminate();
    return rc;
}
