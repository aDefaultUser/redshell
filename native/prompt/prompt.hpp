#pragma once
#include <memory>
#include <string_view>

#include "fonts/font.hpp"

namespace native {
class PressStart {
public:
    PressStart(const Font& font, std::u16string_view message, float baseline);
    ~PressStart();
    void draw(float elapsed);

private:
    struct Data;
    std::unique_ptr<Data> d;
};
}  // namespace native
