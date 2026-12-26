#pragma once
#include <string>
#include <vector>
struct OcrPage { int page = 0; std::string text; double latency_ms = 0; int width = 0; int height = 0; };
struct OcrOptions {
    std::string tesseractBin;
    std::string tessdataDir;
    std::string language = "eng";
    int maxDim = 1600;
};
bool ocrDocument(const std::string& bytes, const std::string& mime, int pageStart, int pageEnd,
                 const OcrOptions& opts, std::vector<OcrPage>& pages, std::string& error);
std::string tesseractVersion(const std::string& forcedBin = "");
