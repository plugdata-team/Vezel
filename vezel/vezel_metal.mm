#include "vezel.h"

#include <Foundation/Foundation.h>
#include <CoreText/CoreText.h>

JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE("-Wsign-conversion", "-Wfloat-conversion", "-Wfloat-equal", "-Wshadow", "-Wswitch-enum")
#if JUCE_CLANG
JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE("-Wimplicit-int-float-conversion", "-Wimplicit-float-conversion", "-Wnullable-to-nonnull-conversion", "-Wgnu-statement-expression", "-Wdeprecated-anon-enum-enum-conversion")
#endif

#if VEZEL_METAL
#    include "source/VZBackendMetal.mm"
#endif

// JUCE can't read the outlines of some system fonts, for example PingFang
juce::Path getSystemOutline(juce::Typeface const& typeface, int const glyph);
juce::Path getSystemOutline(juce::Typeface const& typeface, int const glyph)
{
    __block juce::Path outline;
    @autoreleasepool {
        auto* const family = [NSString stringWithUTF8String:typeface.getName().toRawUTF8()];
        auto* const attributes = @{ (id)kCTFontFamilyNameAttribute : family, (id)kCTFontStyleNameAttribute : [NSString stringWithUTF8String:typeface.getStyle().toRawUTF8()] };
        auto const descriptor = CTFontDescriptorCreateWithAttributes((CFDictionaryRef)attributes);
        auto const font = CTFontCreateWithFontDescriptor(descriptor, 1000.0, nullptr);

        // Otherwise it's another font, that has other glyphs
        auto const foundFamily = CTFontCopyFamilyName(font);
        if ([family isEqualToString:(NSString*)foundFamily]) {
            if (auto const path = CTFontCreatePathForGlyph(font, static_cast<CGGlyph>(glyph), nullptr)) {
                CGPathApplyWithBlock(path, ^(CGPathElement const* element) {
                    auto const getPoint = [element](int const i) { return juce::Point(element->points[i].x, -element->points[i].y).toFloat() / 1000.0f; };
                    switch (element->type) {
                    case kCGPathElementMoveToPoint: outline.startNewSubPath(getPoint(0)); break;
                    case kCGPathElementAddLineToPoint: outline.lineTo(getPoint(0)); break;
                    case kCGPathElementAddQuadCurveToPoint: outline.quadraticTo(getPoint(0), getPoint(1)); break;
                    case kCGPathElementAddCurveToPoint: outline.cubicTo(getPoint(0), getPoint(1), getPoint(2)); break;
                    case kCGPathElementCloseSubpath: outline.closeSubPath(); break;
                    }
                });
                CGPathRelease(path);
            }
        }
        CFRelease(foundFamily);
        CFRelease(font);
        CFRelease(descriptor);
    }
    return outline;
}
