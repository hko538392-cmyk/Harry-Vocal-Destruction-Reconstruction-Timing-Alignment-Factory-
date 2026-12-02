#include "SpikeCli.h"
#include <iostream>
int main(int argc, char** argv)
{
    return hvda::spike::runSpike(std::vector<std::string>(argv + 1, argv + argc), std::cout, std::cerr);
}
