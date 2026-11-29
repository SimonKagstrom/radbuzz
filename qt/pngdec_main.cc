#include <PNGdec.h>
#include <fstream>
#include <iterator>
#include <iostream>
#include <vector>


int
PngDraw(PNGDRAW* pDraw)
{
    return 1;
}

int main(int argc, const char *argv[])
{
    PNG png;

    std::vector<uint8_t> data;
    if (argc > 1)
    {
        std::ifstream file(argv[1], std::ios::binary);
        if (!file)
        {
            std::cerr << "Failed to open file: " << argv[1] << "\n";
            return 1;
        }
        data = std::vector<uint8_t>(std::istreambuf_iterator<char>(file),
                        std::istreambuf_iterator<char>());
    }
    else
    {
        std::cerr << "Usage: " << argv[0] << " <png_file>\n";
        return 1;
    }


    auto rc = png.openFLASH(data.data(), data.size(), PngDraw);
    if (rc != PNG_SUCCESS)
    {
        std::cerr << "Failed to open PNG: " << rc << "\n";
        return 1;
    }
    int a = 0;
    rc = png.decode(&a, 0);
    if (rc != PNG_SUCCESS)
    {
        std::cerr << "Failed to decode PNG: " << rc << "\n";
        return 1;
    }

    return 0;
}