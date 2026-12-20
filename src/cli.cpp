#include <hazar/reader.hpp>
#include <hazar/vm.hpp>

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace {

bool read_file(const char* path, std::string& out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return true;
}

std::string read_stdin() {
    const std::string input((std::istreambuf_iterator<char>(std::cin)),
                            std::istreambuf_iterator<char>());
    return input;
}

}

int main(int argc, char** argv) {
    if (argc > 2) {
        std::cerr << "usage: hazarc [file]\n";
        return 1;
    }
    std::string input;
    if (argc == 2) {
        if (!read_file(argv[1], input)) {
            std::cerr << "failed to read file: " << argv[1] << '\n';
            return 1;
        }
    } else {
        input = read_stdin();
    }
    hazar::VM vm;
    hazar::Reader reader(std::move(input));
    std::vector<hazar::Value> emissions;
    reader.read(vm, emissions);
    reader.pretty_print(emissions, std::cout);
    return 0;
}
