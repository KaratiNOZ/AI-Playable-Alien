using System;
using System.Collections.Generic;
using System.Globalization;
using System.Windows;
using System.Windows.Media;

internal static class PosterTypography
{
    internal static FormattedText Text(string text, FontFamily family, FontWeight weight, double size, double dpi)
    {
        return new FormattedText(text, CultureInfo.CurrentUICulture, FlowDirection.LeftToRight,
            new Typeface(family, FontStyles.Normal, weight, FontStretches.Normal), size, Brushes.Black, dpi);
    }

    internal static Geometry Outline(string text, FontFamily family, FontWeight weight, double size,
        double tracking, double dpi, out double width, out double height)
    {
        var group = new GeometryGroup();
        var letters = StringInfo.GetTextElementEnumerator(text);
        width = 0;
        height = 0;
        while (letters.MoveNext())
        {
            var glyph = Text(letters.GetTextElement(), family, weight, size, dpi);
            group.Children.Add(glyph.BuildGeometry(new Point(width, 0)));
            width += glyph.WidthIncludingTrailingWhitespace + tracking;
            height = Math.Max(height, glyph.Height);
        }
        width = Math.Max(0, width - tracking);
        group.Freeze();
        return group;
    }
}

internal sealed class PosterLabel : FrameworkElement
{
    internal static readonly DependencyProperty BrushProperty = DependencyProperty.Register(
        "Brush", typeof(Brush), typeof(PosterLabel), new FrameworkPropertyMetadata(null, FrameworkPropertyMetadataOptions.AffectsRender));

    private readonly List<Geometry> lines = new List<Geometry>();
    private readonly double lineHeight;
    private readonly double width;

    internal PosterLabel(string[] text, FontFamily family, double size, double tracking, double leading, double dpi)
    {
        lineHeight = size * leading;
        foreach (var line in text)
        {
            double advance, height;
            var geometry = PosterTypography.Outline(line, family, FontWeights.SemiBold, size, tracking * size, dpi,
                out advance, out height);
            lines.Add(geometry);
            width = Math.Max(width, Math.Max(advance, geometry.Bounds.Width));
        }
        IsHitTestVisible = false;
    }

    protected override Size MeasureOverride(Size availableSize)
    {
        return new Size(Math.Ceiling(width), lines.Count * lineHeight);
    }

    protected override void OnRender(DrawingContext dc)
    {
        var brush = (Brush)GetValue(BrushProperty);
        for (int i = 0; i < lines.Count; ++i)
        {
            var bounds = lines[i].Bounds;
            dc.PushTransform(new TranslateTransform((ActualWidth - bounds.Width) / 2 - bounds.Left,
                i * lineHeight + (lineHeight - bounds.Height) / 2 - bounds.Top));
            dc.DrawGeometry(brush, null, lines[i]);
            dc.Pop();
        }
    }
}

internal sealed class PosterPattern : FrameworkElement
{
    internal static readonly DependencyProperty StrokeProperty = DependencyProperty.Register(
        "Stroke", typeof(Brush), typeof(PosterPattern), new FrameworkPropertyMetadata(null, FrameworkPropertyMetadataOptions.AffectsRender));

    private readonly Geometry word;
    private readonly double advance;
    private const double LineHeight = 96 * 0.95;

    internal PosterPattern(FontFamily family, double dpi)
    {
        double advance, height;
        word = PosterTypography.Outline("ALIEN", family, FontWeights.SemiBold, 96, -0.03 * 96, dpi,
            out advance, out height);
        this.advance = advance + 25;
        IsHitTestVisible = false;
    }

    protected override void OnRender(DrawingContext dc)
    {
        var pen = new Pen((Brush)GetValue(StrokeProperty), 1);
        double x = (ActualWidth - (advance * 4 + word.Bounds.Width)) / 2 - word.Bounds.Left;
        double y = (ActualHeight - LineHeight * 9) / 2 + (LineHeight - word.Bounds.Height) / 2 - word.Bounds.Top;
        for (int row = 0; row < 9; ++row)
            for (int repetition = 0; repetition < 5; ++repetition)
            {
                double offset = row % 2 == 1 ? -300 : 0;
                dc.PushTransform(new TranslateTransform(x + offset + repetition * advance, y + row * LineHeight));
                dc.DrawGeometry(null, pen, word);
                dc.Pop();
            }
    }
}
