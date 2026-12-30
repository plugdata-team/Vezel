/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

// JUCE can't read the outlines of some system fonts, for example PingFang
static juce::Path getSystemOutline(juce::Typeface const& typeface, int const glyph)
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
