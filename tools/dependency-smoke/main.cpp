#include <QApplication>
#include <QImage>
#include <QLabel>
#include <QPixmap>
#include <QSvgRenderer>
#include <QVBoxLayout>
#include <QWidget>
#include <Mlt.h>
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void verifyMedia(const char* mediaPath, const QString& imagePath)
{
    std::cerr << "Checking MLT media producer...\n";
    Mlt::Profile profile;
    profile.set_width(320);
    profile.set_height(180);
    profile.set_frame_rate(30, 1);
    profile.set_sample_aspect(1, 1);
    profile.set_display_aspect(16, 9);
    profile.set_progressive(1);
    profile.set_explicit(1);

    Mlt::Producer source(profile, "avformat", mediaPath);
    require(source.is_valid(), "MLT avformat producer is unavailable or media could not be opened.");
    Mlt::Filter audioConvert(profile, "audioconvert");
    require(audioConvert.is_valid() && source.attach(audioConvert) == 0,
            "MLT audio format conversion is unavailable.");
    require(source.get_length() >= 30, "Source duration was not decoded correctly.");
    source.seek(10);
    std::cerr << "Decoding video frame...\n";
    const auto frame = std::unique_ptr<Mlt::Frame>(source.get_frame());
    require(frame && frame->is_valid(), "MLT did not produce a frame.");
    auto format = mlt_image_rgb;
    int width = 320, height = 180;
    const auto* pixels = frame->get_image(format, width, height);
    require(pixels && format == mlt_image_rgb && width == 320 && height == 180,
            "MLT did not decode the expected RGB frame.");
    const int pixelOffset = ((height / 2) * width + width / 2) * 3;
    require(pixels[pixelOffset] > 180 && pixels[pixelOffset + 1] < 60 && pixels[pixelOffset + 2] < 60,
            "Expected red source frame; placeholder or incorrect decode detected.");

    auto audioFormat = mlt_audio_s16;
    std::cerr << "Decoding audio...\n";
    int rate = 48000, channels = 2, samples = 1600;
    const auto* audio = static_cast<const std::int16_t*>(frame->get_audio(audioFormat, rate, channels, samples));
    std::cerr << "Audio format=" << audioFormat << ", rate=" << rate
              << ", channels=" << channels << ", samples=" << samples << '\n';
    require(audio && audioFormat == mlt_audio_s16 && channels > 0 && samples > 0,
            "MLT audio decode failed.");
    require(std::any_of(audio, audio + channels * samples, [](auto value) { return value != 0; }),
            "Decoded audio unexpectedly contains only silence.");

    Mlt::Filter volume(profile, "volume");
    std::cerr << "Checking filter and consumer plugins...\n";
    Mlt::Filter crop(profile, "qtcrop");
    Mlt::Consumer xml(profile, "xml");
    Mlt::Consumer playback(profile, "sdl2");
    require(volume.is_valid() && crop.is_valid() && xml.is_valid() && playback.is_valid(),
            "Required MLT filter/consumer plugins are unavailable.");

    QSvgRenderer svg(QByteArray("<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16'><rect width='16' height='16' fill='red'/></svg>"));
    std::cerr << "Rendering Qt widget...\n";
    require(svg.isValid(), "Qt SVG plugin is unavailable.");
    QImage decoded(pixels, width, height, width * 3, QImage::Format_RGB888);
    QWidget widget;
    auto* layout = new QVBoxLayout(&widget);
    auto* title = new QLabel(QString("Qt %1 + MLT: decoded video and audio").arg(qVersion()), &widget);
    auto* preview = new QLabel(&widget);
    preview->setPixmap(QPixmap::fromImage(decoded.copy()));
    layout->addWidget(title);
    layout->addWidget(preview);
    widget.resize(480, 260);
    widget.ensurePolished();
    layout->activate();
    QImage rendered(widget.size(), QImage::Format_ARGB32_Premultiplied);
    rendered.fill(Qt::transparent);
    widget.render(&rendered);
    require(rendered.save(imagePath), "Qt widget image could not be saved.");
    std::cout << "PASS: Qt " << qVersion() << "; MLT media decode, audio decode, plugins, SVG and offscreen widgets.\n";
}
}

int main(int argc, char** argv)
{
    std::cerr << "Initializing Qt...\n";
    QApplication app(argc, argv);
    if (argc != 3) {
        std::cerr << "Usage: dependency-smoke <red-video-with-audio.mp4> <widget.png>\n";
        return 2;
    }
    std::cerr << "Initializing MLT...\n";
    const auto moduleDirectory = qgetenv("MLT_REPOSITORY");
    if (moduleDirectory.isEmpty() || !Mlt::Factory::init(moduleDirectory.constData())) {
        std::cerr << "MLT factory initialization failed.\n";
        return 1;
    }
    int result = 0;
    try { verifyMedia(argv[1], QString::fromLocal8Bit(argv[2])); }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    std::cerr << "Closing MLT...\n";
    Mlt::Factory::close();
    return result;
}
