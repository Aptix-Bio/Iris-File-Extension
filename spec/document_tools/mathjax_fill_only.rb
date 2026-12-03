# frozen_string_literal: true

# Loaded after asciidoctor-pdf-mathjax by cmake/build_document.cmake.
#
# MathJax wraps each equation's glyphs in <g stroke="currentColor"
# stroke-width="0">. In SVG a zero stroke width paints no stroke, but prawn-svg
# 0.34.2 strokes any shape whose stroke is not "none" and writes the width as
# PDF line width 0, which PDF defines as the thinnest line a device can draw,
# so every glyph gains an outline and the equations read as bold beside the
# text. The glyphs are filled shapes, so the stroke is dropped before the SVG
# is embedded. The fix is held to the versions it was written against.
ife_patched = { 'asciidoctor-pdf-mathjax' => '0.11.0', 'prawn-svg' => '0.34.2' }
ife_patched.each do |name, version|
  loaded = Gem.loaded_specs[name]&.version&.to_s
  next if loaded == version

  raise "spec/document_tools/mathjax_fill_only.rb patches #{name} #{version}, and #{loaded.inspect} is " \
        'loaded: check whether the zero-width stroke is still drawn, then update or remove this file'
end

module IfeMathjaxFillOnly
  ZERO_WIDTH_STROKE = '<g stroke="currentColor" fill="currentColor" stroke-width="0"'
  FILL_ONLY = '<g stroke="none" fill="currentColor"'

  def stem_to_svg(latex_content, is_inline, math_font)
    svg, error = super
    return [svg, error] if svg.nil?

    unless svg.include?(ZERO_WIDTH_STROKE)
      raise "MathJax's SVG no longer opens with #{ZERO_WIDTH_STROKE}: update spec/document_tools/mathjax_fill_only.rb"
    end
    [svg.sub(ZERO_WIDTH_STROKE, FILL_ONLY), error]
  end
end

AsciidoctorPDFExtensions.prepend(IfeMathjaxFillOnly)
