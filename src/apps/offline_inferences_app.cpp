#include <arduous/api/arduous_model_io_config.hpp>
#include <arduous/api/arduous_plugin_api.hpp>
#include <arduous/apps/offline_inferences_app.hpp>
#include <arduous/utils/audio_utils.hpp>
#include <arduous/utils/json_utils.hpp>
#include <arduous/utils/npy.hpp>
#include <arduous/utils/time_utils.hpp>
#include <filesystem>
#include <format>
#include <magic_enum/magic_enum.hpp>
#include <sndfile_wrapper/sndfile_wrapper.hpp>

namespace fs = std::filesystem;

OfflineInferenceApp::OfflineInferenceApp(const cxxopts::ParseResult args) :
    AppBase(args),
    _input_audio_path{args[INPUT_KEY].as<std::string>()},
    _output_audio_path{args[OUTPUT_KEY].as<std::string>()} {
    load_model_config(args[MODEL_TYPE_KEY].as<std::string>(), args[MODEL_CONFIG_KEY].as<std::string>());
}

void OfflineInferenceApp::run() {
    // Open audio file
    SoundFileReader<float, SF_FORMAT_WAV> input_audio{_input_audio_path,
                                                      _model_io_config.sample_rate,
                                                      _model_io_config.audio_in.channels};

    std::vector<float> input_audio_vec(input_audio.frames(), 0.f);
    size_t             read_samples = 0;
    const size_t       chunk        = 1024;
    while (read_samples < input_audio_vec.size()) {
        size_t to_read = std::min(chunk, input_audio_vec.size() - read_samples);
        size_t n       = input_audio.read(input_audio_vec.data() + read_samples, to_read);
        if (n == 0) break;
        read_samples += n;
    }
    arduous::ArduousInputView model_in_buffer;
    model_in_buffer.data        = input_audio_vec.data();
    model_in_buffer.channels    = input_audio.channels();
    model_in_buffer.frames      = input_audio_vec.size();
    model_in_buffer.sample_rate = input_audio.sample_rate();
    model_in_buffer.layout      = _model_io_config.audio_in.layout;
    std::vector<int64_t> latencies;

    auto res = process_audio(model_in_buffer, latencies);
    std::cout << std::format("Processed {} samples\n", res.data.size());
    // save audio output(s)
    save_audio_output(res.info);
    // save latencies
    save_latencies_to_npy(latencies);
}

arduous::ArduousOutput OfflineInferenceApp::process_audio(const arduous::ArduousInputView& mix,
                                                          std::vector<int64_t>&            latencies) {
    // prepare I/O buffers
    std::vector<float> in_buffer(_model_io_config.audio_in.length, 0.f);
    std::vector<float> model_output(_model_io_config.audio_out.channels * _model_io_config.audio_out.length, 0.f);
    std::vector<float> output(_model_io_config.audio_out.channels * mix.frames, 0.f);

    arduous::ArduousInputView  model_in_buffer;
    arduous::ArduousOutputView model_out_buffer;
    arduous::ArduousOutputView model_out_full;

    model_in_buffer.data        = in_buffer.data();
    model_in_buffer.channels    = mix.channels;
    model_in_buffer.frames      = _model_io_config.audio_in.length;
    model_in_buffer.sample_rate = _model_io_config.sample_rate;
    model_in_buffer.layout      = _model_io_config.audio_in.layout;

    model_out_buffer.data        = model_output.data();
    model_out_buffer.channels    = _model_io_config.audio_out.channels;
    model_out_buffer.sample_rate = _model_io_config.sample_rate;
    model_out_buffer.layout      = _model_io_config.audio_out.layout;

    model_out_full.data        = output.data();
    model_out_full.channels    = _model_io_config.audio_out.channels;
    model_out_full.sample_rate = _model_io_config.sample_rate;
    model_out_full.layout      = _model_io_config.audio_out.layout;

    // run inferences
    // mesure latencies
    int          frame_count   = 0;
    const size_t target_frames = _model_io_config.audio_in.length;

    size_t read = 0;
    while (read < mix.frames) {
        auto filled = std::min(target_frames, mix.frames - read);
        std::memcpy(in_buffer.data(), mix.data + read, sizeof(float) * filled);
        read += filled;

        if (filled < target_frames) {
            std::cout << "Padded last buffer because only " << filled << " frames were left (instead of "
                      << target_frames << ")" << std::endl;
            std::fill(in_buffer.begin() + filled, in_buffer.end(), 0.0f);

            read += (mix.frames - read);
        }

        auto beg = tic();
        _model->process(model_in_buffer, model_out_buffer);
        latencies.push_back(toc(beg));
        postprocess(model_out_buffer, model_out_full, frame_count, output.size());
        frame_count++;
    }

    model_out_full.frames_written = output.size();
    auto res                      = arduous::ArduousOutput{.data = output, .info = model_out_full};
    res.info.data                 = res.data.data();
    return res;
}

void OfflineInferenceApp::postprocess(arduous::ArduousOutputView& new_output,
                                      arduous::ArduousOutputView& full_output,
                                      const size_t                current_frame_idx,
                                      const size_t                expected_final_output_size) {
    // if the output layout is planar, we move the channels to their corresponding location:
    // [chan0_buf0, chan1_buf0, ..., chanm_buf0, chan0_buf1, ..., chanm_bufn] -> [chan0_buf0, chan0_buf1, ...,
    // chan0_bufn, chan1_buf0, ..., chanm_bufn]
    if (new_output.layout == arduous::ChannelLayout::Planar) {
        const size_t channel_size                = new_output.frames_written / new_output.channels;
        const size_t expected_final_channel_size = expected_final_output_size / new_output.channels;

        for (auto channel = 0; channel < new_output.channels; ++channel) {
            std::memcpy(full_output.data + channel * expected_final_channel_size + current_frame_idx * channel_size,
                        new_output.data + channel * channel_size,
                        channel_size * sizeof(float));
        }
    }
}

void OfflineInferenceApp::save_audio_output(const arduous::ArduousOutputView& output) {
    if (output.layout == arduous::ChannelLayout::Planar) {
        const size_t channel_length = output.frames_written / output.channels;
        for (auto channel = 0; channel < output.channels; ++channel) {
            fs::path filename = fs::path(_output_audio_path) / std::format("output_channel_{}.wav", channel);
            SoundFileWriter<float, SF_FORMAT_WAV> writer{filename.c_str(), (int)output.sample_rate, 1};

            peak_normalize({output.data + channel_length * channel, channel_length}, 0.5);
            writer.write(output.data + channel_length * channel, channel_length);
        }
    } else {
        fs::path                              filename = fs::path(_output_audio_path) / "output.wav";
        SoundFileWriter<float, SF_FORMAT_WAV> writer{filename.c_str(), (int)output.sample_rate, (int)output.channels};
        peak_normalize({output.data, output.frames_written}, 0.5);
        writer.write(output.data, output.frames_written);
    }
}

void OfflineInferenceApp::save_latencies_to_npy(std::span<const int64_t> latencies) {
    npy::npy_data<float> latencies_npy;
    latencies_npy.data.assign(latencies.begin(), latencies.end());
    latencies_npy.shape = {latencies.size()};

    const std::string path{std::format("{}/latencies.npy", _output_audio_path)};
    std::cout << "Writing latencies to " << path << std::endl;
    npy::write_npy(path, latencies_npy);
}

void OfflineInferenceApp::load_model_config(const std::string model_type, const std::string path_to_config) {
    auto io_config   = json_from_filename(path_to_config);
    _model_io_config = io_config.get<arduous::ModelIOConfig>();
    _model           = arduous::Factory::create(model_type)(_session_handler.session(), io_config);
}