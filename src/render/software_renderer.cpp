#include "starfox/render/software_renderer.hpp"
#include "starfox/compat/bit_cast.hpp"
#include "starfox/render/face_material.hpp"
#include "starfox/render/source_shading.hpp"
#include "starfox/render/source_polygon_spans.hpp"
#include "starfox/render/shadow_scene.hpp"

#include "starfox/simulation/math.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <numeric>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace starfox::render {
namespace {

constexpr double kTau = 6.283185307179586476925286766559;

struct Vec3 {
    double x{};
    double y{};
    double z{};
};

struct ScreenPoint {
    double x{};
    double y{};
    double z{};
    bool visible{};
};

struct TexturePoint {
    double u{};
    double v{};
};

// MPLANCLP uses a Q15 normal in camera space and a signed world distance.
// Keep the positive side. Clipping UVs at the same t avoids texture jumps.
template<class Point>
void clip_model_plane(std::vector<Point>& points,SoftwareRenderer::ClipPlane plane,
    std::vector<TexturePoint>* uv=nullptr) {
    const auto distance=[&](const Point& p) {
        return p.x*plane[0]+p.y*plane[1]+p.z*plane[2]-32768.*plane[3];
    };
    if(std::all_of(points.begin(),points.end(),[&](const Point& p){return distance(p)>=0;}))return;
    std::vector<Point> out;
    std::vector<TexturePoint> tex;
    for(std::size_t i=0;i<points.size();++i) {
        auto j=(i+1)%points.size();
        const auto& a=points[i];const auto& b=points[j];
        const double da=distance(a),db=distance(b);
        if(da>=0){out.push_back(a);if(uv)tex.push_back((*uv)[i]);}
        if((da<0)==(db<0) || (points.size()==2 && i==1) || da==0 || db==0)continue;
        const double t=da/(da-db);
        out.push_back({std::lerp(a.x,b.x,t),std::lerp(a.y,b.y,t),std::lerp(a.z,b.z,t)});
        if(uv)tex.push_back({std::lerp((*uv)[i].u,(*uv)[j].u,t),std::lerp((*uv)[i].v,(*uv)[j].v,t)});
    }
    points.swap(out);
    if(uv)uv->swap(tex);
}

struct RasterVertex {
    ScreenPoint point{};
    TexturePoint texture{};
};

std::int16_t rounded_word(double value) {
    return starfox::simulation::wrap16(
        static_cast<std::int64_t>(std::lround(value)));
}

std::int16_t midpoint_word(std::int16_t a, std::int16_t b) {
    const auto sum = starfox::simulation::add16(a, b);
    // Super FX DIV2 is ASR with its documented -1 -> 0 correction.
    if (sum == -1) return 0;
    return starfox::simulation::wrap16(
        starfox::simulation::arithmetic_shift_right(sum, 1));
}

Vec3 near_intersection(Vec3 a, Vec3 b, bool word_exact) {
    if (!word_exact) {
        const auto denominator = a.z - b.z;
        const auto amount = denominator == 0.0 ? 0.0 : a.z / denominator;
        return {
            a.x + (b.x - a.x) * amount,
            a.y + (b.y - a.y) * amount,
            0.0,
        };
    }

    auto ax = rounded_word(a.x);
    auto ay = rounded_word(a.y);
    auto az = rounded_word(a.z);
    auto bx = rounded_word(b.x);
    auto by = rounded_word(b.y);
    auto bz = rounded_word(b.z);
    if (az < 0 && bz >= 0) {
        std::swap(ax, bx);
        std::swap(ay, by);
        std::swap(az, bz);
    }

    // MCLIP.MC repeatedly bisects the camera-space edge with 16-bit ADD and
    // DIV2 instructions. Its final point is the first midpoint whose z is 0.
    for (auto iteration = 0; iteration < 32; ++iteration) {
        const auto middle_z = midpoint_word(az, bz);
        const auto middle_x = midpoint_word(ax, bx);
        const auto middle_y = midpoint_word(ay, by);
        if (middle_z == 0) {
            return {static_cast<double>(middle_x),
                static_cast<double>(middle_y), 0.0};
        }
        if (middle_z < 0) {
            if (middle_z == bz && middle_x == bx && middle_y == by) break;
            bx = middle_x;
            by = middle_y;
            bz = middle_z;
        } else {
            if (middle_z == az && middle_x == ax && middle_y == ay) break;
            ax = middle_x;
            ay = middle_y;
            az = middle_z;
        }
    }

    // Retain a safe fallback for malformed host-authored preview geometry.
    if (az == 0) return {static_cast<double>(ax), static_cast<double>(ay), 0.0};
    if (bz == 0) return {static_cast<double>(bx), static_cast<double>(by), 0.0};
    const auto denominator = static_cast<double>(az) - bz;
    const auto amount = denominator == 0.0 ? 0.0
        : static_cast<double>(az) / denominator;
    return {
        std::trunc(ax + (bx - ax) * amount),
        std::trunc(ay + (by - ay) * amount),
        0.0,
    };
}

bool clip_near_line(Vec3& a, Vec3& b, bool word_exact) {
    const auto a_behind = a.z < 0.0;
    const auto b_behind = b.z < 0.0;
    if (a_behind && b_behind) return false;
    if (a_behind) a = near_intersection(a, b, word_exact);
    if (b_behind) b = near_intersection(a, b, word_exact);
    return true;
}

std::vector<Vec3> clip_near_polygon(
    const std::vector<Vec3>& input, bool word_exact) {
    std::vector<Vec3> output;
    if (input.empty()) return output;
    output.reserve(input.size() + 2U);
    for (std::size_t index = 0; index < input.size(); ++index) {
        const auto& current = input[index];
        const auto& next = input[(index + 1U) % input.size()];
        const auto current_inside = current.z >= 0.0;
        const auto next_inside = next.z >= 0.0;
        if (current_inside) {
            output.push_back(current);
            if (!next_inside) {
                output.push_back(near_intersection(current, next, word_exact));
            }
        } else if (next_inside) {
            output.push_back(near_intersection(current, next, word_exact));
        }
    }
    return output;
}

ScreenPoint project_point(
    const Vec3& point,
    double focal_length,
    bool word_exact,
    double vanish_x,
    double vanish_y,
    bool subpixel = false) {
    if (word_exact && focal_length == 256.0) {
        const auto original_z = rounded_word(point.z);
        auto z = original_z;
        if (z < 0) z = starfox::simulation::wrap16(-static_cast<std::int32_t>(z));
        if (z == 0) z = 1;
        const auto magnitude = [](std::int16_t value) {
            return value < 0
                ? static_cast<std::uint16_t>(
                    -static_cast<std::uint16_t>(value))
                : static_cast<std::uint16_t>(value);
        };
        const auto x_word = rounded_word(point.x);
        const auto y_word = rounded_word(point.y);
        const auto x_magnitude = magnitude(x_word);
        const auto y_magnitude = magnitude(y_word);
        const auto z_magnitude = static_cast<std::uint16_t>(z);
        std::uint16_t projected_x{};
        std::uint16_t projected_y{};
        const auto dominant = std::max(x_magnitude, y_magnitude);
        if (dominant != 0U) {
            // MDO_PROJECT performs an unsigned (coordinate*256)/z. Once the
            // dominant quotient reaches 16384 it saturates that axis at
            // 16383 and derives the minor axis from the original ratio.
            const auto dominant_quotient =
                (static_cast<std::uint32_t>(dominant) << 8U) / z_magnitude;
            if (dominant_quotient >= 16'384U) {
                const auto minor = std::min(x_magnitude, y_magnitude);
                const auto minor_projected = static_cast<std::uint16_t>(
                    static_cast<std::uint32_t>(minor) * 16'383U / dominant);
                if (x_magnitude >= y_magnitude) {
                    projected_x = 16'383U;
                    projected_y = minor_projected;
                } else {
                    projected_y = 16'383U;
                    projected_x = minor_projected;
                }
            } else {
                projected_x = static_cast<std::uint16_t>(
                    (static_cast<std::uint32_t>(x_magnitude) << 8U) / z_magnitude);
                projected_y = static_cast<std::uint16_t>(
                    (static_cast<std::uint32_t>(y_magnitude) << 8U) / z_magnitude);
            }
        }
        const auto signed_projection = [original_z](
            std::uint16_t projected, std::int16_t coordinate) {
            const auto negative = (coordinate < 0) != (original_z < 0);
            return negative
                ? starfox::simulation::wrap16(-static_cast<std::int32_t>(projected))
                : static_cast<std::int16_t>(projected);
        };
        const auto projected_x_word = starfox::simulation::add16(
            signed_projection(projected_x, x_word),
            rounded_word(vanish_x));
        const auto projected_y_word = starfox::simulation::add16(
            signed_projection(projected_y, y_word),
            rounded_word(vanish_y));
        return {static_cast<double>(projected_x_word),
            static_cast<double>(projected_y_word), point.z, original_z >= 0};
    }
    const auto projection_z = point.z == 0.0 ? 1.0 : point.z;
    const auto projected_x = point.x * focal_length / projection_z;
    const auto projected_y = point.y * focal_length / projection_z;
    return {
        vanish_x + (subpixel ? projected_x : std::trunc(projected_x)),
        vanish_y + (subpixel ? projected_y : std::trunc(projected_y)),
        point.z,
        point.z >= 0.0,
    };
}

bool source_visibility(
    const assets::Visibility& visibility,
    const std::vector<ScreenPoint>& projected,
    const std::vector<Vec3>& transformed) {
    if (visibility.a >= projected.size() || visibility.b >= projected.size()
        || visibility.c >= projected.size()) {
        return false;
    }
    const auto& a = projected[visibility.a];
    const auto& b = projected[visibility.b];
    const auto& c = projected[visibility.c];
    // MSH_VIZIS performs all four projected differences in 16-bit Super FX
    // registers, then subtracts the two signed 16x16 products as a wrapping
    // 32-bit value. Using host doubles here gave a different facing result
    // whenever a near-plane projection crossed the signed screen-word seam;
    // the intro lasers would then expose a broad side face as a full-screen
    // wedge, especially while Original Speed held that source frame longer.
    const auto bx = starfox::simulation::subtract16(
        rounded_word(b.x), rounded_word(a.x));
    const auto by = starfox::simulation::subtract16(
        rounded_word(b.y), rounded_word(a.y));
    const auto cx = starfox::simulation::subtract16(
        rounded_word(c.x), rounded_word(a.x));
    const auto cy = starfox::simulation::subtract16(
        rounded_word(c.y), rounded_word(a.y));
    const auto cross = static_cast<std::int64_t>(bx) * cy
        - static_cast<std::int64_t>(by) * cx;
    const auto signed_area = starfox::bit_cast<std::int32_t>(
        static_cast<std::uint32_t>(cross));
    const auto odd_behind = (transformed[visibility.a].z < 0.0)
        != ((transformed[visibility.b].z < 0.0)
            != (transformed[visibility.c].z < 0.0));
    return (signed_area < 0) != odd_behind;
}

bool continuous_visibility(
    const assets::Visibility& visibility,
    const std::vector<Vec3>& transformed) {
    if (visibility.a >= transformed.size()
        || visibility.b >= transformed.size()
        || visibility.c >= transformed.size()) {
        return false;
    }
    const auto& a = transformed[visibility.a];
    const auto& b = transformed[visibility.b];
    const auto& c = transformed[visibility.c];
    // The signed projected area, after source_visibility's odd-behind
    // correction, has the same sign as this camera-space determinant. Use
    // that equivalent form for Render Upscale so a visibility triple close
    // to z=0 cannot wrap or quantize through a different facing for one host
    // presentation. At the exact tangent the projected source area is
    // undefined/zero; retaining the face prevents a one-frame hole between
    // the two otherwise-visible neighbouring poses.
    const auto determinant =
        a.x * (b.y * c.z - b.z * c.y)
        - a.y * (b.x * c.z - b.z * c.x)
        + a.z * (b.x * c.y - b.y * c.x);
    const auto coordinate_scale = std::max({
        std::abs(a.x), std::abs(a.y), std::abs(a.z),
        std::abs(b.x), std::abs(b.y), std::abs(b.z),
        std::abs(c.x), std::abs(c.y), std::abs(c.z), 1.0});
    const auto tangent_tolerance = coordinate_scale * coordinate_scale
        * coordinate_scale * 1.0e-12;
    return determinant <= tangent_tolerance;
}

RasterVertex interpolate_at(
    const RasterVertex& a, const RasterVertex& b, double amount) {
    return {
        {
            a.point.x + (b.point.x - a.point.x) * amount,
            a.point.y + (b.point.y - a.point.y) * amount,
            a.point.z + (b.point.z - a.point.z) * amount,
            true,
        },
        {
            a.texture.u + (b.texture.u - a.texture.u) * amount,
            a.texture.v + (b.texture.v - a.texture.v) * amount,
        },
    };
}

template <typename Inside, typename Intersect>
std::vector<RasterVertex> clip_screen_edge(
    const std::vector<RasterVertex>& input,
    Inside inside,
    Intersect intersect) {
    std::vector<RasterVertex> output;
    if (input.empty()) return output;
    output.reserve(input.size() + 2U);
    auto previous = input.back();
    auto previous_inside = inside(previous);
    for (const auto& current : input) {
        const auto current_inside = inside(current);
        if (current_inside != previous_inside) {
            output.push_back(intersect(previous, current));
        }
        if (current_inside) output.push_back(current);
        previous = current;
        previous_inside = current_inside;
    }
    return output;
}

// Scan conversion is the only stage that follows the render scale. Projection,
// visibility and clipping all stay on the source raster, so a scaled frame
// resolves exactly the same geometry with finer scan lines.
class StoredRasterScope {
public:
    StoredRasterScope(Framebuffer& target, std::uint32_t scale) noexcept
        : target_(target), previous_(target.draw_scale()) {
        if (scale > 1U) target_.set_draw_scale(1U);
    }
    ~StoredRasterScope() { target_.set_draw_scale(previous_); }
    StoredRasterScope(const StoredRasterScope&) = delete;
    StoredRasterScope& operator=(const StoredRasterScope&) = delete;

private:
    Framebuffer& target_;
    std::uint32_t previous_;
};

void scale_to_stored(ScreenPoint& point, std::uint32_t scale) noexcept {
    if (scale <= 1U) return;
    point.x *= static_cast<double>(scale);
    point.y *= static_cast<double>(scale);
}

std::vector<RasterVertex> clip_screen_polygon(
    std::vector<RasterVertex> polygon,
    const Framebuffer& target,
    bool source_exact) {
    // MOBJ.MC stores m_xright/m_ybot as the first coordinates outside the
    // viewport (224/192), and MCLIP.MC intersects edges with those values.
    // Keeping the intersection on that exclusive plane is important because
    // the source scan converter omits its terminal bottom scanline.
    const auto right = static_cast<double>(target.width());
    const auto bottom = static_cast<double>(target.height());
    if (source_exact) {
        const auto source_value_at = [](std::int16_t inside_value,
                                         std::int16_t outside_value,
                                         std::int16_t inside_axis,
                                         std::int16_t outside_axis,
                                         std::int16_t boundary) {
            const auto numerator = starfox::simulation::subtract16(
                boundary, inside_axis);
            const auto denominator = starfox::simulation::subtract16(
                outside_axis, inside_axis);
            const auto difference = starfox::simulation::subtract16(
                outside_value, inside_value);
            if (denominator == 0) return inside_value;
            const auto quotient = static_cast<std::int32_t>(numerator)
                * static_cast<std::int32_t>(difference) / denominator;
            return starfox::simulation::add16(inside_value,
                starfox::simulation::wrap16(quotient));
        };
        const auto clip_edge = [&source_value_at](
                                   const std::vector<RasterVertex>& input,
                                   bool vertical,
                                   std::int16_t boundary,
                                   bool keep_less) {
            std::vector<RasterVertex> output;
            if (input.empty()) return output;
            output.reserve(input.size() + 2U);
            const auto coordinate = [vertical](const RasterVertex& vertex) {
                return rounded_word(vertical
                    ? vertex.point.x : vertex.point.y);
            };
            const auto inside = [&coordinate, boundary, keep_less](
                                    const RasterVertex& vertex) {
                const auto value = coordinate(vertex);
                return keep_less ? value < boundary : value >= boundary;
            };
            auto previous = input.back();
            auto previous_inside = inside(previous);
            for (const auto& current : input) {
                const auto current_inside = inside(current);
                if (current_inside != previous_inside) {
                    // MCLIP.MC's *2 entry points swap an outside->inside
                    // edge, so every signed division is anchored at the
                    // endpoint that remains inside the clip window.
                    const auto& anchor = previous_inside ? previous : current;
                    const auto& outside = previous_inside ? current : previous;
                    const auto anchor_axis = coordinate(anchor);
                    const auto outside_axis = coordinate(outside);
                    auto intersection = anchor;
                    if (vertical) {
                        intersection.point.x = boundary;
                        intersection.point.y = source_value_at(
                            rounded_word(anchor.point.y),
                            rounded_word(outside.point.y),
                            anchor_axis, outside_axis, boundary);
                    } else {
                        intersection.point.x = source_value_at(
                            rounded_word(anchor.point.x),
                            rounded_word(outside.point.x),
                            anchor_axis, outside_axis, boundary);
                        intersection.point.y = boundary;
                    }
                    intersection.texture.u = source_value_at(
                        rounded_word(anchor.texture.u),
                        rounded_word(outside.texture.u),
                        anchor_axis, outside_axis, boundary);
                    intersection.texture.v = source_value_at(
                        rounded_word(anchor.texture.v),
                        rounded_word(outside.texture.v),
                        anchor_axis, outside_axis, boundary);
                    intersection.point.visible = true;
                    output.push_back(intersection);
                }
                if (current_inside) output.push_back(current);
                previous = current;
                previous_inside = current_inside;
            }
            return output;
        };
        polygon = clip_edge(polygon, true, 0, false);
        polygon = clip_edge(polygon, true,
            static_cast<std::int16_t>(target.width()), true);
        polygon = clip_edge(polygon, false, 0, false);
        polygon = clip_edge(polygon, false,
            static_cast<std::int16_t>(target.height()), true);
        return polygon;
    }
    polygon = clip_screen_edge(polygon,
        [](const RasterVertex& vertex) { return vertex.point.x >= 0.0; },
        [](const RasterVertex& a, const RasterVertex& b) {
            const auto denominator = b.point.x - a.point.x;
            return interpolate_at(a, b,
                denominator == 0.0 ? 0.0 : -a.point.x / denominator);
        });
    polygon = clip_screen_edge(polygon,
        [right](const RasterVertex& vertex) { return vertex.point.x < right; },
        [right](const RasterVertex& a, const RasterVertex& b) {
            const auto denominator = b.point.x - a.point.x;
            return interpolate_at(a, b, denominator == 0.0 ? 0.0
                : (right - a.point.x) / denominator);
        });
    polygon = clip_screen_edge(polygon,
        [](const RasterVertex& vertex) { return vertex.point.y >= 0.0; },
        [](const RasterVertex& a, const RasterVertex& b) {
            const auto denominator = b.point.y - a.point.y;
            return interpolate_at(a, b,
                denominator == 0.0 ? 0.0 : -a.point.y / denominator);
        });
    polygon = clip_screen_edge(polygon,
        [bottom](const RasterVertex& vertex) { return vertex.point.y < bottom; },
        [bottom](const RasterVertex& a, const RasterVertex& b) {
            const auto denominator = b.point.y - a.point.y;
            return interpolate_at(a, b, denominator == 0.0 ? 0.0
                : (bottom - a.point.y) / denominator);
        });
    return polygon;
}

bool clip_screen_line(
    ScreenPoint& a,
    ScreenPoint& b,
    const Framebuffer& target,
    bool source_exact) {
    if (source_exact) {
        const auto clip_edge = [&a, &b](
                                   bool vertical,
                                   std::int16_t boundary,
                                   bool keep_less) {
            const auto coordinate = [vertical](const ScreenPoint& point) {
                return rounded_word(vertical ? point.x : point.y);
            };
            const auto inside = [keep_less, boundary](std::int16_t value) {
                return keep_less ? value < boundary : value >= boundary;
            };
            const auto a_axis = coordinate(a);
            const auto b_axis = coordinate(b);
            const auto a_inside = inside(a_axis);
            const auto b_inside = inside(b_axis);
            if (!a_inside && !b_inside) return false;
            if (a_inside && b_inside) return true;
            auto& outside = a_inside ? b : a;
            const auto& anchor = a_inside ? a : b;
            const auto anchor_axis = coordinate(anchor);
            const auto outside_axis = coordinate(outside);
            const auto denominator = starfox::simulation::subtract16(
                outside_axis, anchor_axis);
            const auto interpolate = [anchor_axis, outside_axis, boundary,
                                      denominator](double inside_value,
                                                   double outside_value) {
                if (denominator == 0) return rounded_word(inside_value);
                const auto numerator = starfox::simulation::subtract16(
                    boundary, anchor_axis);
                const auto difference = starfox::simulation::subtract16(
                    rounded_word(outside_value), rounded_word(inside_value));
                const auto quotient = static_cast<std::int32_t>(numerator)
                    * static_cast<std::int32_t>(difference) / denominator;
                return starfox::simulation::add16(
                    rounded_word(inside_value),
                    starfox::simulation::wrap16(quotient));
            };
            if (vertical) {
                outside.x = boundary;
                outside.y = interpolate(anchor.y, outside.y);
            } else {
                outside.x = interpolate(anchor.x, outside.x);
                outside.y = boundary;
            }
            outside.visible = true;
            return true;
        };
        return clip_edge(true, 0, false)
            && clip_edge(true, static_cast<std::int16_t>(target.width()), true)
            && clip_edge(false, 0, false)
            && clip_edge(false, static_cast<std::int16_t>(target.height()), true);
    }
    auto first = RasterVertex{a, {}};
    auto second = RasterVertex{b, {}};
    auto enter = 0.0;
    auto leave = 1.0;
    const auto dx = second.point.x - first.point.x;
    const auto dy = second.point.y - first.point.y;
    const auto clip = [&enter, &leave](double direction, double distance) {
        if (direction == 0.0) return distance >= 0.0;
        const auto amount = distance / direction;
        if (direction < 0.0) {
            if (amount > leave) return false;
            enter = std::max(enter, amount);
        } else {
            if (amount < enter) return false;
            leave = std::min(leave, amount);
        }
        return true;
    };
    const auto right = static_cast<double>(target.width());
    const auto bottom = static_cast<double>(target.height());
    if (!clip(-dx, first.point.x)
        || !clip(dx, right - first.point.x)
        || !clip(-dy, first.point.y)
        || !clip(dy, bottom - first.point.y)
        || enter > leave) {
        return false;
    }
    const auto original_first = first;
    const auto original_second = second;
    first = interpolate_at(original_first, original_second, enter);
    second = interpolate_at(original_first, original_second, leave);
    a = first.point;
    b = second.point;
    return true;
}

Vec3 rotate(const assets::Vec3i& point, const RenderPose& pose, std::uint8_t shift) {
    const auto factor = pose.scale * static_cast<double>(std::uint32_t{1} << shift);
    Vec3 value{point.x * factor, point.y * factor, point.z * factor};
    if (pose.use_rotation_matrix) {
        if (pose.subpixel_projection) {
            constexpr auto q15 = 32'768.0;
            const auto transform = [&pose, &value](std::size_t column) {
                return value.x * pose.rotation_matrix[column] / q15
                    + value.y * pose.rotation_matrix[3U + column] / q15
                    + value.z * pose.rotation_matrix[6U + column] / q15;
            };
            value = {transform(0), transform(1), transform(2)};
            value.x += pose.x;
            value.y += pose.y;
            value.z += pose.z;
            return value;
        }
        const auto transform = [&pose, &value](std::size_t column) {
            const auto x = starfox::simulation::wrap16(
                static_cast<std::int64_t>(std::lround(value.x)));
            const auto y = starfox::simulation::wrap16(
                static_cast<std::int64_t>(std::lround(value.y)));
            const auto z = starfox::simulation::wrap16(
                static_cast<std::int64_t>(std::lround(value.z)));
            auto result = starfox::simulation::multiply_q15(
                x, pose.rotation_matrix[column]);
            result = starfox::simulation::add16(result,
                starfox::simulation::multiply_q15(
                    y, pose.rotation_matrix[3U + column]));
            result = starfox::simulation::add16(result,
                starfox::simulation::multiply_q15(
                    z, pose.rotation_matrix[6U + column]));
            return static_cast<double>(result);
        };
        value = {transform(0), transform(1), transform(2)};
        value.x = starfox::simulation::add16(rounded_word(value.x),
            rounded_word(pose.x));
        value.y = starfox::simulation::add16(rounded_word(value.y),
            rounded_word(pose.y));
        value.z = starfox::simulation::add16(rounded_word(value.z),
            rounded_word(pose.z));
        return value;
    }
    const auto pitch = pose.pitch * kTau / 65'536.0;
    const auto yaw = pose.yaw * kTau / 65'536.0;
    const auto roll = pose.roll * kTau / 65'536.0;

    const auto cx = std::cos(pitch);
    const auto sx = std::sin(pitch);
    const auto cy = std::cos(yaw);
    const auto sy = std::sin(yaw);
    const auto cz = std::cos(roll);
    const auto sz = std::sin(roll);

    value = {value.x, value.y * cx - value.z * sx, value.y * sx + value.z * cx};
    value = {value.x * cy + value.z * sy, value.y, -value.x * sy + value.z * cy};
    value = {value.x * cz - value.y * sz, value.x * sz + value.y * cz, value.z};
    value.x += pose.x;
    value.y += pose.y;
    value.z += pose.z;
    return value;
}

Vec3 explosion_offset(
    const assets::Face& face, const RenderPose& pose) {
    if (pose.explosion_progress == 0U) return {};
    auto direction_pose = pose;
    direction_pose.x = 0.0;
    direction_pose.y = 0.0;
    direction_pose.z = 0.0;
    direction_pose.scale = 1.0;
    // MOBJ's mexpfacesinit negates the source X/Z face-normal bytes, rotates
    // that vector through m_mat, then forces Y downward before multiplying by
    // al_count and dividing by four.
    auto direction = rotate(
        {-face.normal.x, face.normal.y, -face.normal.z}, direction_pose, 0U);
    direction.y = -std::abs(direction.y);
    const auto expand = [progress = pose.explosion_phase.value_or(
        double(pose.explosion_progress))](double value) {
        const auto rounded = static_cast<std::int32_t>(std::lround(value));
        const auto low = static_cast<std::int32_t>(std::floor(progress));
        const auto high = static_cast<std::int32_t>(std::ceil(progress));
        const auto offset = [rounded](std::int32_t count) {
            return starfox::simulation::arithmetic_shift_right(rounded*count,2U);
        };
        return std::lerp(double(offset(low)),double(offset(high)),
            progress-double(low));
    };
    return {expand(direction.x), expand(direction.y), expand(direction.z)};
}

std::int32_t wide_edge_increment(
    std::int32_t difference, std::int32_t scanlines) noexcept {
    if (scanlines <= 0) return 0;
    const auto reciprocal = scanlines == 1
        ? 32'767 : 32'768 / scanlines;
    return starfox::simulation::arithmetic_shift_right(
        static_cast<std::int32_t>(difference * reciprocal), 7);
}

std::int16_t source_edge_increment(
    std::int32_t difference, std::int32_t scanlines) noexcept {
    return starfox::simulation::wrap16(
        wide_edge_increment(difference, scanlines));
}

std::int16_t source_advance_edge(
    std::int16_t position, std::int16_t increment) noexcept {
    auto advanced = starfox::simulation::add16(position, increment);
    // MDRAWP.MC's deliberate workaround catches only the narrow wrapped
    // interval immediately below x=0. Valid clipped x>=128 also has bit 15
    // set, but remains negative after adding $0800 and is left untouched.
    if (advanced < 0
        && starfox::simulation::add16(advanced, 0x0800) >= 0) {
        advanced = 0;
    }
    return advanced;
}

std::int32_t source_fixed_integer(std::int16_t value) noexcept {
    return static_cast<std::uint16_t>(value) >> 8U;
}

bool record_span(Framebuffer& target,int left,int right,int y,FaceColour colour,
    std::uint8_t base,SurfaceBuffer* surfaces,const SurfaceSample& surface) {
    auto* commands=target.command_buffer();
    if(!commands || target.draw_scale()!=1) return false;
    RasterCommand command;
    command.left=left;command.right=right+1;command.top=y;command.bottom=y+1;
    command.even=std::uint8_t(base+colour.even);command.odd=std::uint8_t(base+colour.odd);
    command.dither=colour.dither;command.tag=target.layer_override()<0?1:target.layer_override();
    command.has_surface=surfaces!=nullptr;
    command.surface={surface.normal_x,surface.normal_y,surface.normal_z,surface.depth};
    commands->add(command);return true;
}

void fill_source_polygon(
    Framebuffer& target,
    const std::vector<RasterVertex>& polygon,
    FaceColour colour,
    std::uint8_t colour_index_base,
    const RenderPose& pose,
    bool winding_independent,
    SurfaceBuffer* surfaces,
    const SurfaceSample& surface) {
    std::vector<SourceSpanPoint> points;
    points.reserve(polygon.size());
    for(const auto& vertex:polygon) points.push_back({
        std::clamp<std::int32_t>(static_cast<std::int32_t>(std::lround(vertex.point.x)),
            0,static_cast<std::int32_t>(target.width())),
        std::clamp<std::int32_t>(static_cast<std::int32_t>(std::lround(vertex.point.y)),
            0,static_cast<std::int32_t>(target.height()))});
    const SourceSpanModes modes{pose.wireframe_mode,pose.wobble_mode,
        pose.cel_mode,pose.wave_mode,winding_independent,pose.wave_offset,pose.animation_frame};
    source_polygon_spans(points,target.width(),modes,[&](SourcePolygonSpan span) {
        if(record_span(target,span.left,span.right,span.y,colour,colour_index_base,surfaces,surface)) return;
        for(auto x=span.left;x<=span.right;++x) {
            const auto index=std::uint8_t(colour_index_base
                +(colour.dither && ((x^span.y)&1)?colour.odd:colour.even));
            target.set(x,span.y,index);
            if(colour.dither) target.annotate_dither(x,span.y,
                std::uint8_t(colour_index_base+colour.even),std::uint8_t(colour_index_base+colour.odd));
            if(surfaces) surfaces->set(x,span.y,surface,index);
        }
    });
}

void fill_source_textured_polygon(
    Framebuffer& target,
    const std::vector<RasterVertex>& polygon,
    const assets::TextureImage& texture,
    std::int32_t texture_scroll_x,
    std::int32_t texture_scroll_y,
    std::uint8_t colour_index_base,
    bool winding_independent,
    bool perspective,
    SurfaceBuffer* surfaces,
    const SurfaceSample& surface) {
    if (polygon.size() < 3U) return;
    const ScopedLayer texture_layer{target, PixelLayer::textured_geometry};
    struct Point {
        std::int32_t x{};
        std::int32_t y{};
        std::int32_t u{};
        std::int32_t v{};
    };
    std::vector<Point> points;
    points.reserve(polygon.size());
    for (const auto& vertex : polygon) {
        points.push_back({
            std::clamp<std::int32_t>(static_cast<std::int32_t>(std::lround(vertex.point.x)),
                0, static_cast<std::int32_t>(target.width())),
            std::clamp<std::int32_t>(static_cast<std::int32_t>(std::lround(vertex.point.y)),
                0, static_cast<std::int32_t>(target.height())),
            static_cast<std::int32_t>(std::lround(vertex.texture.u)),
            static_cast<std::int32_t>(std::lround(vertex.texture.v)),
        });
    }

    auto minimum = std::size_t{};
    auto maximum_y = points.front().y;
    for (std::size_t index = 1; index < points.size(); ++index) {
        if (points[index].y < points[minimum].y) minimum = index;
        maximum_y = std::max(maximum_y, points[index].y);
    }
    auto y = points[minimum].y;
    if (y == maximum_y) return;
    const auto fixed = [](std::int32_t value) {
        return starfox::simulation::wrap16(
            static_cast<std::int64_t>(value) << 8U);
    };
    const auto extended_x = target.width() > 224U;
    const auto fixed_x = [extended_x](std::int32_t value) {
        return extended_x
            ? value << 8U
            : static_cast<std::int32_t>(starfox::simulation::wrap16(
                static_cast<std::int64_t>(value) << 8U));
    };
    const auto integer_x = [extended_x](std::int32_t value) {
        return extended_x
            ? starfox::simulation::arithmetic_shift_right(value, 8)
            : source_fixed_integer(static_cast<std::int16_t>(value));
    };
    const auto rounded_x = [extended_x, &integer_x](std::int32_t value) {
        return extended_x
            ? starfox::simulation::arithmetic_shift_right(value + 127, 8)
            : integer_x(starfox::simulation::add16(
                static_cast<std::int16_t>(value), 127));
    };
    const auto advance_x = [extended_x](
                               std::int32_t value, std::int32_t increment) {
        return extended_x
            ? value + increment
            : static_cast<std::int32_t>(source_advance_edge(
                static_cast<std::int16_t>(value),
                static_cast<std::int16_t>(increment)));
    };
    const auto edge_increment = [extended_x](
                                    std::int32_t difference,
                                    std::int32_t scanlines) {
        return extended_x
            ? wide_edge_increment(difference, scanlines)
            : static_cast<std::int32_t>(
                source_edge_increment(difference, scanlines));
    };

    struct Tracer {
        std::size_t vertex{};
        int direction{};
        std::int32_t x{};
        std::int16_t u{};
        std::int16_t v{};
        std::int32_t x_increment{};
        std::int16_t u_increment{};
        std::int16_t v_increment{};
        std::int32_t remaining{};
    };
    Tracer left{minimum, 1, fixed_x(points[minimum].x),
        fixed(points[minimum].u), fixed(points[minimum].v)};
    Tracer right{minimum, -1, fixed_x(points[minimum].x),
        fixed(points[minimum].u), fixed(points[minimum].v)};
    const auto begin_segment = [
                                   &points, &fixed, &fixed_x, &rounded_x,
                                   &edge_increment, &y](Tracer& tracer) {
        const auto count = points.size();
        auto start_x = rounded_x(tracer.x);
        auto start_u = source_fixed_integer(tracer.u);
        auto start_v = source_fixed_integer(tracer.v);
        for (std::size_t guard = 0; guard < count; ++guard) {
            tracer.vertex = tracer.direction > 0
                ? (tracer.vertex + 1U) % count
                : (tracer.vertex + count - 1U) % count;
            const auto& endpoint = points[tracer.vertex];
            const auto scanlines = endpoint.y - y;
            if (scanlines < 0) return false;
            if (scanlines == 0) {
                start_x = endpoint.x;
                start_u = endpoint.u;
                start_v = endpoint.v;
                tracer.x = fixed_x(start_x);
                tracer.u = fixed(start_u);
                tracer.v = fixed(start_v);
                continue;
            }
            tracer.x = fixed_x(start_x);
            tracer.u = fixed(start_u);
            tracer.v = fixed(start_v);
            tracer.x_increment = edge_increment(
                endpoint.x - start_x, scanlines);
            tracer.u_increment = source_edge_increment(
                endpoint.u - start_u, scanlines);
            tracer.v_increment = source_edge_increment(
                endpoint.v - start_v, scanlines);
            tracer.remaining = scanlines;
            return true;
        }
        return false;
    };

    const auto width = static_cast<std::size_t>(texture.u_mask) + 1U;
    while (y < maximum_y) {
        if (left.remaining == 0 && !begin_segment(left)) return;
        if (right.remaining == 0 && !begin_segment(right)) return;
        auto x1 = integer_x(left.x);
        auto x2 = integer_x(right.x);
        const auto next_left_u = source_advance_edge(
            left.u, left.u_increment);
        const auto next_left_v = source_advance_edge(
            left.v, left.v_increment);
        const auto next_right_u = source_advance_edge(
            right.u, right.u_increment);
        const auto next_right_v = source_advance_edge(
            right.v, right.v_increment);
        auto span_u = left.u;
        auto span_v = left.v;
        auto span_right_u = next_right_u;
        auto span_right_v = next_right_v;
        if (winding_independent && x2 < x1) {
            // Keep the corresponding affine texture endpoints attached to
            // whichever edge is now the left side of the stored raster.
            std::swap(x1, x2);
            span_u = right.u;
            span_v = right.v;
            span_right_u = next_left_u;
            span_right_v = next_left_v;
        }
        const auto emit_span=[&](int x1,int x2,std::int16_t u,std::int16_t v,
                                 std::int16_t u_increment,std::int16_t v_increment) {
            auto* commands=target.command_buffer();
            if(commands && target.draw_scale()==1) {
                RasterCommand command;
                command.left=x1;command.right=x2+1;command.top=y;command.bottom=y+1;
                command.tag=std::uint32_t(PixelLayer::textured_geometry);command.textured=1;
                command.texture_offset=commands->texture(texture.texels);
                command.u_mask=texture.u_mask;command.v_mask=texture.v_mask;command.colour_base=colour_index_base;
                command.u=std::uint16_t(u);command.v=std::uint16_t(v);command.du=u_increment;command.dv=v_increment;
                command.reserved0=std::uint32_t(texture_scroll_x);command.reserved1=std::uint32_t(texture_scroll_y);
                command.has_surface=surfaces!=nullptr;
                command.surface={surface.normal_x,surface.normal_y,surface.normal_z,surface.depth};
                commands->add(command);
            } else for (auto x = x1; x <= x2; ++x) {
                const auto sample_u = (source_fixed_integer(u)
                    + texture_scroll_x) & texture.u_mask;
                const auto sample_v = (source_fixed_integer(v)
                    + texture_scroll_y) & texture.v_mask;
                const auto texel = texture.texels[
                    static_cast<std::size_t>(sample_v) * width
                    + static_cast<std::size_t>(sample_u)];
                if (texel != 0U) {
                    const auto palette_index = static_cast<std::uint8_t>(
                        colour_index_base + texel);
                    target.set(x, y, palette_index);
                    if (surfaces != nullptr) {
                        surfaces->set(x, y, surface, palette_index);
                    }
                }
                u = starfox::simulation::add16(u, u_increment);
                v = starfox::simulation::add16(v, v_increment);
            }
        };
        if(perspective && x2>=x1) {
            // The clipped polygon carries u/z, v/z and 1/z. Recover UV at
            // both edges and subdivide only when reciprocal depth changes.
            const auto edge=[&](const Tracer& tracer) {
                const auto& b=polygon[tracer.vertex];
                const auto& a=polygon[(tracer.vertex+polygon.size()-tracer.direction)%polygon.size()];
                const double t=std::clamp((y+.5-a.point.y)/(b.point.y-a.point.y),0.,1.);
                return interpolate_at(a,b,t);
            };
            auto a=edge(left),b=edge(right);
            if(a.point.x>b.point.x)std::swap(a,b);
            const auto sample=[&](int x) {
                const auto t=std::clamp((x+.5-a.point.x)/std::max(1e-9,b.point.x-a.point.x),0.,1.);
                const auto p=interpolate_at(a,b,t);
                return TexturePoint{256.*p.texture.u/p.point.z,256.*p.texture.v/p.point.z};
            };
            const int step=std::abs(a.point.z-b.point.z)<1e-8 ? x2-x1+1 : 8;
            for(int x=x1;x<=x2;x+=step) {
                const int last=std::min<std::int32_t>(x2,x+step-1);
                const auto start=sample(x),end=sample(last);
                const auto q=[](double v){return simulation::wrap16(std::lround(v));};
                const auto divisor=std::max(1,last-x);
                emit_span(x,last,q(start.u),q(start.v),q((end.u-start.u)/divisor),q((end.v-start.v)/divisor));
            }
        } else if (x2 >= x1) {
            const auto span = x2 - x1;
            const auto reciprocal = span == 0 ? std::int16_t{}
                : static_cast<std::int16_t>(
                    span == 1 ? 32'767 : 32'768 / span);
            const auto u_increment = starfox::simulation::multiply_q15(
                starfox::simulation::subtract16(span_right_u, span_u), reciprocal);
            const auto v_increment = starfox::simulation::multiply_q15(
                starfox::simulation::subtract16(span_right_v, span_v), reciprocal);
            emit_span(x1,x2,span_u,span_v,u_increment,v_increment);
        }
        left.x = advance_x(left.x, left.x_increment);
        left.u = next_left_u;
        left.v = next_left_v;
        right.x = advance_x(right.x, right.x_increment);
        right.u = next_right_u;
        right.v = next_right_v;
        --left.remaining;
        --right.remaining;
        ++y;
    }
}

void draw_line(
    Framebuffer& target,
    ScreenPoint a,
    ScreenPoint b,
    FaceColour colour,
    std::uint8_t colour_index_base,
    std::uint32_t render_scale, std::uint8_t wireframe_thickness) {
    auto x0 = static_cast<int>(std::lround(a.x));
    auto y0 = static_cast<int>(std::lround(a.y));
    const auto x1 = static_cast<int>(std::lround(b.x));
    const auto y1 = static_cast<int>(std::lround(b.y));
    const auto dx = std::abs(x1 - x0);
    const auto sx = x0 < x1 ? 1 : -1;
    const auto dy = std::abs(y1 - y0);
    const auto sy = y0 < y1 ? 1 : -1;
    // Lines and their dither stay one logical pixel wide at every supported
    // render scale, up to GPU FAST's 10x (matching spans_portable). The old
    // 4x ceiling only mirrored the previous maximum scale.
    const auto dither_scale = static_cast<int>(std::clamp<std::uint32_t>(render_scale, 1U, 10U));
    const auto thickness = static_cast<int>(std::clamp<std::uint32_t>(render_scale, 1U, 10U)
        * std::clamp<unsigned>(wireframe_thickness, 1U, 4U));
    const auto offset = (thickness - 1) / 2;
    const auto plot = [&] {
        if(auto* commands=target.command_buffer()) {
            RasterCommand command;
            command.left=x0-offset;command.top=y0-offset;
            command.right=command.left+thickness;command.bottom=command.top+thickness;
            command.even=std::uint8_t(colour_index_base+colour.even);
            command.odd=std::uint8_t(colour_index_base+colour.odd);command.dither=colour.dither;
            command.reserved0=dither_scale;
            command.tag=target.layer_override()<0?1:target.layer_override();
            commands->add(command);return;
        }
        // Keep one logical pixel of wire thickness when the model raster is
        // supersampled. A single stored pixel shrinks to 1/scale on screen.
        for (int row = 0; row < thickness; ++row) {
            for (int column = 0; column < thickness; ++column) {
                const auto x = x0 + column - offset;
                const auto y = y0 + row - offset;
                target.set(x, y, static_cast<std::uint8_t>(colour_index_base
                    + (colour.dither && (((x / dither_scale) ^ (y / dither_scale)) & 1) != 0
                        ? colour.odd : colour.even)));
                if(colour.dither) target.annotate_dither(x,y,std::uint8_t(colour_index_base+colour.even),std::uint8_t(colour_index_base+colour.odd));
            }
        }
    };
    // MDRAWC.MC mline uses a major-axis counter and a floor(major/2)
    // accumulator. Its strict-underflow tie rule differs from the common
    // symmetric Bresenham formulation by one pixel on half-slope lines.
    if (dx >= dy) {
        auto error = dx >> 1;
        for (auto count = dx + 1; count != 0; --count) {
            plot();
            error -= dy;
            if (error < 0) {
                error += dx;
                y0 += sy;
            }
            x0 += sx;
        }
    } else {
        auto error = dy >> 1;
        for (auto count = dy + 1; count != 0; --count) {
            plot();
            error -= dx;
            if (error < 0) {
                error += dy;
                x0 += sx;
            }
            y0 += sy;
        }
    }
}

void draw_textured_sprite(
    Framebuffer& target,
    const ScreenPoint& centre,
    const assets::TextureImage& texture,
    std::uint8_t colour_index_base) {
    if (centre.z < 32.0) return;
    const auto source_width = static_cast<std::int32_t>(texture.u_mask) + 1;
    const auto source_height = static_cast<std::int32_t>(texture.v_mask) + 1;
    const auto centre_x = static_cast<std::int32_t>(std::lround(centre.x));
    const auto centre_y = static_cast<std::int32_t>(std::lround(centre.y));
    const auto z = static_cast<std::int32_t>(
        static_cast<std::uint16_t>(rounded_word(centre.z)));

    // msh_s_sprite clears m_sprangle, derives source size from m_sprmask,
    // and passes 256 for 32px sheets or 128 for 64px sheets to mshowspr.
    // mshowspr turns that into an 8.8 source-coordinate increment.
    const auto input_scale = source_width == 64 ? 128 : 256;
    auto increment = static_cast<std::int32_t>(
        (static_cast<std::int64_t>(z) * input_scale) >> 8U);
    if (increment == 0) increment = 1;
    if (increment > 32'767) increment = 32'767;
    const auto half_extent = source_width * 128 / increment;
    const auto unclipped_left = centre_x - half_extent;
    const auto unclipped_top = centre_y - half_extent;
    const auto left = std::max<std::int32_t>(0, unclipped_left);
    const auto right = std::min(static_cast<std::int32_t>(target.width()) - 1,
        centre_x + half_extent);
    const auto top = std::max<std::int32_t>(0, unclipped_top);
    const auto bottom = std::min(static_cast<std::int32_t>(target.height()) - 1,
        centre_y + half_extent);
    if (left > right || top > bottom) return;

    // calcxpyp starts at (size/2)<<8 and advances by the effective depth for
    // each destination pixel. Preserve 16-bit register wrapping.
    auto source_y_fixed = starfox::simulation::wrap16(
        static_cast<std::int64_t>(source_width / 2) * 256
        + static_cast<std::int64_t>(top - centre_y) * increment);
    if(auto* commands=target.command_buffer()) {
        const int scale=int(target.draw_scale());RasterCommand command;
        command.left=left*scale;command.top=top*scale;command.right=(right+1)*scale;command.bottom=(bottom+1)*scale;
        command.textured=3;command.texture_offset=commands->texture(texture.texels);
        command.u_mask=texture.u_mask;command.v_mask=texture.v_mask;command.colour_base=colour_index_base;
        command.u=source_width/2*256+(left-centre_x)*increment;command.v=source_y_fixed;
        command.du=increment;command.dv=scale;command.tag=target.layer_override()<0?1:target.layer_override();
        commands->add(command);return;
    }
    for (auto y = top; y <= bottom; ++y) {
        const auto source_y = static_cast<std::uint32_t>(
            static_cast<std::uint16_t>(source_y_fixed) >> 8U);
        auto source_x_fixed = starfox::simulation::wrap16(
            static_cast<std::int64_t>(source_width / 2) * 256
            + static_cast<std::int64_t>(left - centre_x) * increment);
        for (auto x = left; x <= right; ++x) {
            const auto source_x = static_cast<std::uint32_t>(
                static_cast<std::uint16_t>(source_x_fixed) >> 8U);
            if (source_x < static_cast<std::uint32_t>(source_width)
                && source_y < static_cast<std::uint32_t>(source_height)) {
                const auto texel = texture.texels[
                    static_cast<std::size_t>(source_y) * source_width + source_x];
                if (texel != 0U) {
                    target.set(x, y, static_cast<std::uint8_t>(
                        colour_index_base + texel));
                }
            }
            source_x_fixed = starfox::simulation::add16(
                source_x_fixed, static_cast<std::int16_t>(increment));
        }
        source_y_fixed = starfox::simulation::add16(
            source_y_fixed, static_cast<std::int16_t>(increment));
    }
}

void draw_simple_scaled_sprite(
    Framebuffer& target,
    const assets::TextureImage& texture,
    const RenderPose& pose,
    double focal_length,
    std::uint8_t colour_index_base) {
    if (!valid_simple_sprite_depth(pose) || pose.simple_sprite_world_size <= 0
        || !std::isfinite(focal_length) || focal_length<=0. || focal_length>4096.) return;
    for(double value:{pose.x,pose.y,pose.vanish_x,pose.vanish_y})if(!std::isfinite(value))return;
    // Clamp before converting: a positive near depth may otherwise overflow
    // int even though the source sprite extent is limited to 240 pixels.
    const auto dimension=static_cast<int>(std::clamp(std::trunc(
        static_cast<double>(pose.simple_sprite_world_size)*focal_length/pose.z),0.,240.));
    if (dimension == 0) return;
    const auto cx=std::round(pose.vanish_x)+std::trunc(pose.x*focal_length/pose.z);
    const auto cy=std::round(pose.vanish_y)+std::trunc(pose.y*focal_length/pose.z);
    if(!std::isfinite(cx) || !std::isfinite(cy) || cx<-dimension || cy<-dimension
        || cx>double(target.width())+dimension || cy>double(target.height())+dimension
        || cx>std::numeric_limits<int>::max()-240. || cy>std::numeric_limits<int>::max()-240.)return;
    const auto centre_x=static_cast<int>(cx),centre_y=static_cast<int>(cy);
    const auto left = centre_x - dimension / 2;
    const auto top = centre_y - dimension / 2;
    const auto source_width = static_cast<int>(texture.u_mask) + 1;
    const auto source_height = static_cast<int>(texture.v_mask) + 1;
    auto first_x = 0;
    auto last_x = dimension;
    if (pose.effect_clip_right > pose.effect_clip_left) {
        first_x=static_cast<int>(std::clamp<std::int64_t>(std::int64_t(pose.effect_clip_left)-left,0,dimension));
        last_x=static_cast<int>(std::clamp<std::int64_t>(std::int64_t(pose.effect_clip_right)-left,0,dimension));
    }
    if (first_x >= last_x) return;
    if(auto* commands=target.command_buffer()) {
        const int scale=int(target.draw_scale());RasterCommand command;
        command.left=(left+first_x)*scale;command.right=(left+last_x)*scale;
        command.top=top*scale;command.bottom=(top+dimension)*scale;
        command.textured=2;command.texture_offset=commands->texture(texture.texels);
        command.u_mask=texture.u_mask;command.v_mask=texture.v_mask;command.colour_base=colour_index_base;
        command.u=left*scale;command.v=top*scale;command.du=dimension;command.dv=scale;
        command.tag=target.layer_override()<0?1:target.layer_override();
        if(pose.palette_override) command.reserved0=256U+*pose.palette_override;
        commands->add(command);return;
    }
    for (auto y = 0; y < dimension; ++y) {
        const auto source_y = std::min(source_height - 1,
            static_cast<int>(static_cast<std::int64_t>(y) * source_height / dimension));
        for (auto x = first_x; x < last_x; ++x) {
            const auto source_x = std::min(source_width - 1,
                static_cast<int>(static_cast<std::int64_t>(x) * source_width / dimension));
            const auto texel = texture.texels[
                static_cast<std::size_t>(source_y) * source_width
                + static_cast<std::size_t>(source_x)];
            if (texel != 0U) {
                target.set(left + x, top + y,
                    pose.palette_override.value_or(
                        static_cast<std::uint8_t>(colour_index_base + texel)));
            }
        }
    }
}


} // namespace

SoftwareRenderer::SoftwareRenderer(RenderSettings settings) : settings_(settings) {}

void SoftwareRenderer::draw_cockpit_hud(
    const simulation::TrigTables& trigonometry,
    double rotation,
    std::uint8_t colour,
    std::uint8_t damage_flags,
    std::int32_t horizontal_origin,
    Framebuffer& target,
    std::uint8_t normal_colour_override) const {
    // Cockpit lines are plotted on the source raster rather than scan
    // converted, so they carry the same authored resolution as cartridge art
    // and read as blocky next to the filtered HUD around them. Put them in the
    // 2D layer so the filter resolves their diagonals too.
    const ScopedLayer layer{target, PixelLayer::two_d};
    struct HudPoint {
        std::int32_t x{};
        std::int32_t y{};
    };
    rotation = std::fmod(rotation, 256.0);
    if (rotation < 0.0) rotation += 256.0;
    const auto angle = static_cast<std::uint8_t>(rotation);
    const auto next_angle = static_cast<std::uint8_t>(angle + 1U);
    const auto fraction = rotation - angle;
    const auto sine = std::lerp(static_cast<double>(trigonometry.sin8(angle)),
        static_cast<double>(trigonometry.sin8(next_angle)), fraction);
    const auto cosine = std::lerp(static_cast<double>(trigonometry.cos8(angle)),
        static_cast<double>(trigonometry.cos8(next_angle)), fraction);
    const auto scale = static_cast<std::int32_t>(target.draw_scale());
    const StoredRasterScope scale_guard{target, static_cast<std::uint32_t>(scale)};
    const auto rotate = [sine, cosine, scale](std::int32_t x, std::int32_t y) {
        // MROTPNTY loads a signed eight-bit table entry into the high byte of
        // a long product and performs one final ASR: (value * trig) / 512.
        return HudPoint{
            static_cast<std::int32_t>(std::floor((x * cosine + y * sine) * scale / 512.0)),
            static_cast<std::int32_t>(std::floor((y * cosine - x * sine) * scale / 512.0)),
        };
    };
    const auto source_left = horizontal_origin * scale;
    const auto source_right = (horizontal_origin + 224) * scale;
    const auto vanish_x = (horizontal_origin + 112) * scale;
    const auto vanish_y = 96 * scale;
    const auto paint_line = [&target, source_left, source_right,
                             vanish_x, vanish_y, scale](
                                HudPoint a, HudPoint b,
                                std::uint8_t pixel) {
        auto x0 = a.x + vanish_x;
        auto y0 = a.y + vanish_y;
        const auto x1 = b.x + vanish_x;
        const auto y1 = b.y + vanish_y;
        const auto dx = std::abs(x1 - x0);
        const auto sx = x0 < x1 ? 1 : -1;
        const auto dy = std::abs(y1 - y0);
        const auto sy = y0 < y1 ? 1 : -1;
        const auto plot = [&] {
            // Keep the source line weight while allowing sub-source-pixel
            // motion at Render Upscale > 1; never round roll back to 8 bits.
            for (int dy = 0; dy < scale; ++dy) {
                for (int dx = 0; dx < scale; ++dx) {
                    if (x0 + dx >= source_left && x0 + dx < source_right)
                        target.set(x0 + dx, y0 + dy, pixel);
                }
            }
        };
        if (dx >= dy) {
            auto error = dx >> 1;
            for (auto count = dx + 1; count != 0; --count) {
                plot();
                error -= dy;
                if (error < 0) {
                    error += dx;
                    y0 += sy;
                }
                x0 += sx;
            }
        } else {
            auto error = dy >> 1;
            for (auto count = dy + 1; count != 0; --count) {
                plot();
                error -= dx;
                if (error < 0) {
                    error += dy;
                    x0 += sx;
                }
                y0 += sy;
            }
        }
    };
    const auto normal = normal_colour_override != 0U
        ? normal_colour_override
        : static_cast<std::uint8_t>(
            settings_.colour_index_base + (colour & 0x0fU));
    const auto damaged = static_cast<std::uint8_t>(
        settings_.colour_index_base + 2U);
    const auto positive_colour = (damage_flags & 2U) != 0U ? damaged : normal;
    const auto negative_colour = (damage_flags & 1U) != 0U ? damaged : normal;
    const auto line = [&](std::int32_t x1, std::int32_t y1,
                          std::int32_t x2, std::int32_t y2) {
        const auto a = rotate(x1, y1);
        const auto b = rotate(x2, y2);
        paint_line(a, b, positive_colour);
        paint_line({-a.x, -a.y}, {-b.x, -b.y}, negative_colour);
    };

    // Exact MHUD.MC source geometry: the vertical pair plus the mirrored
    // three-line wing indicators.
    line(0, 200, 0, 265);
    line(250, 0, 315, -32);
    line(315, -32, 315, 32);
    line(250, 0, 315, 32);
}

void apply_source_depth_tables(
    const assets::RomImage& rom,
    std::uint32_t depth_table_address,
    std::uint16_t threshold_pointer,
    std::uint16_t colour_pointer,
    std::uint8_t object_depth_offset,
    RenderPose& pose) {
    const auto data_bank = depth_table_address & 0xff0000U;
    if (data_bank >= 0x7e0000U
        || threshold_pointer < 0x8000U || colour_pointer < 0x8000U) {
        pose.has_depth_colour_tables = false;
        return;
    }
    if (object_depth_offset != 0U) {
        // MOBJ replaces the scene pointer with DEPTHTABLES + (offset-1)*4.
        // It does not index relative to the current scene's table. SCRAMBLE
        // uses offset 1 to keep its hangar bright despite tunnel depth cues.
        threshold_pointer = static_cast<std::uint16_t>(depth_table_address
            + static_cast<std::uint16_t>(object_depth_offset - 1U) * 4U);
    }
    for (std::size_t index = 0; index < pose.depth_thresholds.size(); ++index) {
        const auto encoded = starfox::bit_cast<std::int8_t>(
            rom.read8(data_bank | static_cast<std::uint16_t>(
                threshold_pointer + static_cast<std::uint16_t>(index))));
        pose.depth_thresholds[index] = static_cast<std::int16_t>(
            -static_cast<std::int16_t>(encoded) * 256);
    }
    for (std::size_t depth = 0; depth < pose.depth_colour_tables.size(); ++depth) {
        for (std::size_t colour = 0;
             colour < pose.depth_colour_tables[depth].size(); ++colour) {
            pose.depth_colour_tables[depth][colour] = rom.read8(
                data_bank | static_cast<std::uint16_t>(colour_pointer
                    + static_cast<std::uint16_t>(depth * 32U + colour)));
        }
    }
    pose.has_depth_colour_tables = true;
}

void SoftwareRenderer::draw(
    const assets::Shape& shape,const RenderPose& pose,Framebuffer& target,bool clear_target,
    SurfaceBuffer* surfaces,shadows::Scene* shadow_scene,RenderDiagnostics* diagnostics) const {
    draw_impl(shape,pose,target,clear_target,surfaces,shadow_scene,diagnostics,false);
}
void SoftwareRenderer::collect_shadow_casters(const assets::Shape& shape,const RenderPose& pose,shadows::Scene& scene) const {
    Framebuffer unused(1,1);
    draw_impl(shape,pose,unused,false,nullptr,&scene,nullptr,true);
}
PreparedShapePrimitives SoftwareRenderer::prepare_primitives(
    const assets::Shape& shape,const RenderPose& pose) const {
    PreparedShapePrimitives result;
    result.pose=pose;result.colour_index_base=settings_.colour_index_base;
    result.focal_length=settings_.focal_length;
    // No pixel storage proportional to the source viewport, no framebuffer
    // extraction, and no software draw followed by a second geometry pass.
    Framebuffer unused(1,1);
    draw_impl(shape,pose,unused,false,nullptr,nullptr,nullptr,false,&result);
    return result;
}
void SoftwareRenderer::draw_clipped(const assets::Shape& shape,const RenderPose& pose,Framebuffer& frame,
    SurfaceBuffer* surfaces,ClipPlane plane) const {
    draw_impl(shape,pose,frame,false,surfaces,nullptr,nullptr,false,nullptr,plane);
}
void SoftwareRenderer::collect_clipped_casters(const assets::Shape& shape,const RenderPose& pose,
    shadows::Scene& scene,ClipPlane plane) const {
    Framebuffer unused{1,1};
    draw_impl(shape,pose,unused,false,nullptr,&scene,nullptr,true,nullptr,plane);
}
void SoftwareRenderer::draw_impl(
    const assets::Shape& shape,
    const RenderPose& pose,
    Framebuffer& target,
    bool clear_target,
    SurfaceBuffer* surfaces, shadows::Scene* shadow_scene,
    RenderDiagnostics* axis_diagnostics,bool shadow_only,
    PreparedShapePrimitives* primitives,ClipPlane plane) const {
    if (axis_diagnostics) *axis_diagnostics = {};
    if(!primitives && !shadow_only && !target.command_buffer() && settings_.render_scale>1) target.enable_dither_pairs(true);
    // Everything this renderer emits is the Super FX layer, whatever draw
    // scale each path happens to use. Scan conversion drops the scale to 1 and
    // would derive that correctly on its own, but the sprite paths below
    // (simple_scaled_sprite shapes, and sprite faces inside the face loop)
    // deliberately stay on the source raster, so the derivation would read
    // them as cartridge art and hand them to the 2D filter. Declaring the
    // layer once at the entry point makes the classification independent of
    // which path a shape takes.
    const ScopedLayer layer{target, pose.terrain_geometry?PixelLayer::terrain_geometry:pose.world_geometry?PixelLayer::world_geometry:PixelLayer::three_d};
    if (clear_target) {
        target.clear(settings_.background_colour);
        if (surfaces != nullptr) surfaces->clear();
    }
    // Interpolated presentation frames already keep fractional transformed
    // vertices. At a completed 20 Hz source frame the source-exact path
    // quantizes them again; that single-frame snap is hidden by the native
    // raster but becomes visible at higher presentation rates, even at 1x.
    // Use one continuous fractional copy for high-FPS/upscaled scan conversion,
    // visibility and BSP ordering. Mixing its edges with the rounded source
    // copy made whole faces alternate between present and absent on each
    // completed 20 Hz frame.
    const auto continuous_geometry = settings_.render_scale > 1U
        || pose.continuous_geometry;
    auto raster_pose = pose;
    if (continuous_geometry) {
        raster_pose.subpixel_projection = true;
    }
    const auto raster_word_exact = raster_pose.use_rotation_matrix
        && !raster_pose.subpixel_projection;
    if (pose.simple_scaled_sprite) {
        if(shadow_only) return;
        const auto* texture = texture_for_colour(
            shape, pose.simple_sprite_colour, pose.colour_frame);
        if (texture != nullptr) {
            if(primitives) {
                if(valid_simple_sprite_depth(pose) && pose.simple_sprite_world_size>0
                    && std::isfinite(settings_.focal_length) && settings_.focal_length>0.
                    && settings_.focal_length<=4096.) {
                    const auto dimension=std::clamp(std::trunc(
                        double(pose.simple_sprite_world_size)*settings_.focal_length/pose.z),0.,240.);
                    if(dimension>0) {
                        ShapePrimitive primitive;
                        primitive.kind=ShapePrimitiveKind::sprite;
                        primitive.material.texture=texture;primitive.simple_sprite=true;
                        primitive.sprite_half_extent=dimension*.5*pose.z/settings_.focal_length;
                        primitive.vertices.push_back({{pose.x,pose.y,pose.z},{}});
                        primitives->primitives.push_back(std::move(primitive));
                    }
                }
                return;
            }
            // Whole-object sprites (asteroids, explosion billboards) are
            // authored texels point-sampled onto the source raster, not
            // rasterized geometry. They are cartridge art wearing a shape's
            // clothes, so hand them to the 2D layer where a presentation
            // filter can resolve them.
            const ScopedLayer sprite_layer{target, PixelLayer::two_d};
            draw_simple_scaled_sprite(target, *texture, pose,
                settings_.focal_length, settings_.colour_index_base);
        }
        return;
    }
    std::vector<Vec3> transformed_vertices;
    std::vector<ScreenPoint> projected;
    const auto& vertices = shape.frames.empty()
        ? shape.vertices
        : shape.frames[pose.animation_frame % shape.frames.size()].vertices;
    const auto shading = source_shading(pose);
    const auto depth_band = shading.depth_band;
    const auto& light = shading.light;
    transformed_vertices.reserve(vertices.size());
    projected.reserve(vertices.size());
    const auto& word_coordinates = shape.frames.empty()
        ? shape.word_coordinates
        : shape.frames[pose.animation_frame % shape.frames.size()].word_coordinates;
    for (std::size_t index = 0; index < vertices.size(); ++index) {
        const auto& point = vertices[index];
        const auto word = index < word_coordinates.size() && word_coordinates[index];
        auto point_raster_pose = raster_pose;
        if (word) {
            point_raster_pose.scale = 1.0;
        }
        const auto shift = word ? 0U : shape.header.shift;
        // Rasterization, visibility, BSP ordering and shadow casters all use
        // the same selected geometry. The old source-exact second copy was
        // unused whenever continuous geometry selected the fractional copy.
        const auto transformed = rotate(point, point_raster_pose, shift);
        transformed_vertices.push_back(transformed);
        if(!shadow_only) projected.push_back(project_point(
            transformed, settings_.focal_length,
            raster_word_exact, raster_pose.vanish_x, raster_pose.vanish_y,
            raster_pose.subpixel_projection));
    }
    if (shadow_scene != nullptr) {
        // Casters include faces hidden from the camera: they can still block
        // the light. Use the actual animated/transformed mesh, not the native
        // flattened shadow model or an interpolated object-slot history.
        for (const auto& face : shape.faces) {
            if (face.sprite || face.vertex_indices.size() < 3U) continue;
            shadows::Triangle material_triangle;
            if (shadow_scene->reflection_materials() && !pose.collapse_to_axis_line) {
                // CPU reflections intentionally use flat representative
                // materials, not per-hit UV/alpha/colour-warp evaluation.
                // The actual raster material and its PRNG stay untouched.
                const auto material=face_material(shape,face,pose.colour_frame,
                    depth_band,light,pose,std::nullopt,settings_.colour_index_base);
                auto even=material.colour.even, odd=material.colour.dither?material.colour.odd:even;
                bool valid=true;
                if (material.texture) {
                    std::array<unsigned,256> counts{};
                    const auto& texels=material.texture->texels;
                    const auto stride=std::max<std::size_t>(1,texels.size()/32);
                    for(std::size_t i=0;i<texels.size();i+=stride) if(texels[i]) ++counts[texels[i]];
                    const auto most=std::max_element(counts.begin(),counts.end());
                    valid=*most!=0; even=odd=static_cast<std::uint8_t>(most-counts.begin());
                }
                material_triangle.reflection_even=static_cast<std::uint8_t>(settings_.colour_index_base+even);
                material_triangle.reflection_odd=static_cast<std::uint8_t>(settings_.colour_index_base+odd);
                material_triangle.reflection_valid=valid;
            }
            const auto offset = explosion_offset(face, pose);
            const auto point = [&](std::size_t index) {
                const auto& p = transformed_vertices[index];
                return shadows::Vec3{p.x + offset.x, p.y + offset.y, p.z + offset.z};
            };
            const auto first = face.vertex_indices[0];
            if (first >= transformed_vertices.size()) continue;
            for (std::size_t vertex = 1; vertex + 1 < face.vertex_indices.size(); ++vertex) {
                const auto b = face.vertex_indices[vertex], c = face.vertex_indices[vertex + 1];
                if (b < transformed_vertices.size() && c < transformed_vertices.size()) {
                    auto triangle=material_triangle;
                    triangle.a=point(first);triangle.b=point(b);triangle.c=point(c);
                    if(plane==ClipPlane{})shadow_scene->add(triangle);
                    else {
                        std::vector<shadows::Vec3> poly{triangle.a,triangle.b,triangle.c};
                        clip_model_plane(poly,plane);
                        for(std::size_t j=2;j<poly.size();++j) {
                            triangle.a=poly[0];triangle.b=poly[j-1];triangle.c=poly[j];
                            shadow_scene->add(triangle);
                        }
                    }
                }
            }
        }
    }
    if(shadow_only) return;
    const auto& raster_vertices = transformed_vertices;
    const auto& visibility_vertices = raster_vertices;
    const auto& visibility_projected = projected;
    const auto face_visible = [&](const assets::Visibility& visibility) {
        return continuous_geometry
            ? continuous_visibility(visibility, visibility_vertices)
            : source_visibility(
                visibility, visibility_projected, visibility_vertices);
    };

    // MOBJ.MC enters the face pass with r8 holding the end of M_PROJPNTS,
    // then COLOR WARP's mrand macro uses that register directly instead of
    // reading the colour table.  Its 16-bit SWAP/ROR/ADD/ADC/INC sequence is
    // the same one used by MGDOTS.MC.  Animated descriptors loop back through
    // .getwordagain; with warp enabled that consumes another random word.
    auto colour_warp_state = static_cast<std::uint16_t>(
        pose.projected_points_address
        + static_cast<std::uint16_t>(vertices.size() * 6U));
    auto colour_warp_carry = false;
    const auto next_colour_warp_word = [&]()
            -> std::optional<std::uint16_t> {
        if (!pose.colour_warp || pose.force_colour) return std::nullopt;
        auto word = std::uint16_t{};
        for (auto animation_hops = 0; animation_hops < 32; ++animation_hops) {
            const auto swapped = static_cast<std::uint16_t>(
                (colour_warp_state << 8U) | (colour_warp_state >> 8U));
            const auto rotated = static_cast<std::uint16_t>(
                (colour_warp_carry ? 0x8000U : 0U) | (swapped >> 1U));
            colour_warp_carry = (swapped & 1U) != 0U;
            const auto first = static_cast<std::uint32_t>(rotated)
                + colour_warp_state;
            colour_warp_carry = first > 0xffffU;
            const auto second = static_cast<std::uint32_t>(
                static_cast<std::uint16_t>(first)) + colour_warp_state
                + (colour_warp_carry ? 1U : 0U);
            colour_warp_carry = second > 0xffffU;
            colour_warp_state = static_cast<std::uint16_t>(second + 1U);
            word = colour_warp_state;
            if ((word & 0xc000U) != 0x8000U) return word;
        }
        // Corrupt/random data can theoretically select animated material
        // words forever. The hardware has no guard, but bounding a malformed
        // host frame keeps the option from hanging the process.
        return static_cast<std::uint16_t>(word & ~0x8000U);
    };

    if (pose.collapse_to_axis_line && !vertices.empty() && !shape.faces.empty()) {
        const auto [minimum, maximum] = std::minmax_element(
            vertices.begin(), vertices.end(), [](const auto& left, const auto& right) {
                return left.z < right.z;
            });
        Vec3 near_axis{};
        Vec3 far_axis{};
        std::size_t near_count{};
        std::size_t far_count{};
        for (std::size_t index = 0; index < vertices.size(); ++index) {
            if (vertices[index].z == maximum->z) {
                near_axis.x += raster_vertices[index].x;
                near_axis.y += raster_vertices[index].y;
                near_axis.z += raster_vertices[index].z;
                ++near_count;
            }
            if (vertices[index].z == minimum->z) {
                far_axis.x += raster_vertices[index].x;
                far_axis.y += raster_vertices[index].y;
                far_axis.z += raster_vertices[index].z;
                ++far_count;
            }
        }
        if (near_count != 0U && far_count != 0U) {
            near_axis.x /= static_cast<double>(near_count);
            near_axis.y /= static_cast<double>(near_count);
            near_axis.z /= static_cast<double>(near_count);
            far_axis.x /= static_cast<double>(far_count);
            far_axis.y /= static_cast<double>(far_count);
            far_axis.z /= static_cast<double>(far_count);
            if (axis_diagnostics) axis_diagnostics->camera = {{{near_axis.x,near_axis.y,near_axis.z},{far_axis.x,far_axis.y,far_axis.z}}};
            if (clip_near_line(near_axis, far_axis, raster_word_exact)) {
                auto near_screen = project_point(near_axis, settings_.focal_length,
                    raster_word_exact, raster_pose.vanish_x,
                    raster_pose.vanish_y, raster_pose.subpixel_projection);
                auto far_screen = project_point(far_axis, settings_.focal_length,
                    raster_word_exact, raster_pose.vanish_x,
                    raster_pose.vanish_y, raster_pose.subpixel_projection);
                if (axis_diagnostics) axis_diagnostics->projected = {{{near_screen.x,near_screen.y},{far_screen.x,far_screen.y}}};
                if(primitives) {
                    ShapePrimitive primitive;primitive.kind=ShapePrimitiveKind::line;
                    primitive.material=face_material(shape,shape.faces.front(),pose.colour_frame,
                        depth_band,light,pose,next_colour_warp_word(),settings_.colour_index_base);
                    primitive.material.texture=nullptr; // The source line pass uses ink, not UVs.
                    primitive.vertices={{{near_axis.x,near_axis.y,near_axis.z},{}},
                        {{far_axis.x,far_axis.y,far_axis.z},{}}};
                    primitives->primitives.push_back(std::move(primitive));
                    return;
                }
                if (clip_screen_line(near_screen, far_screen, target,
                        raster_word_exact)) {
                    if (axis_diagnostics) {
                        axis_diagnostics->clipped = {{{near_screen.x,near_screen.y},{far_screen.x,far_screen.y}}};
                        axis_diagnostics->visible = true;
                    }
                    const auto material = face_material(shape, shape.faces.front(),
                        pose.colour_frame, depth_band, light, pose,
                        next_colour_warp_word(), settings_.colour_index_base);
                    const StoredRasterScope raster{
                        target, settings_.render_scale};
                    scale_to_stored(near_screen, settings_.render_scale);
                    scale_to_stored(far_screen, settings_.render_scale);
                    draw_line(target, near_screen, far_screen, material.colour,
                        settings_.colour_index_base, settings_.render_scale, settings_.wireframe_thickness);
                }
            }
        }
        return;
    }

    std::vector<const assets::Face*> ordered_faces;
    if (shape.bsp_root_address == 0 || pose.explosion_progress != 0U) {
        ordered_faces.reserve(shape.faces.size());
        for (const auto& face : shape.faces) {
            ordered_faces.push_back(&face);
        }
    } else {
        std::unordered_map<std::uint32_t, const assets::BspNode*> nodes;
        std::unordered_map<std::uint32_t, const assets::BspLeaf*> leaves;
        std::unordered_map<std::uint32_t, const assets::FaceBatch*> batches;
        for (const auto& node : shape.bsp_nodes) {
            nodes.emplace(node.address, &node);
        }
        for (const auto& leaf : shape.bsp_leaves) {
            leaves.emplace(leaf.address, &leaf);
        }
        for (const auto& batch : shape.face_batches) {
            batches.emplace(batch.address, &batch);
        }

        const auto append_batch = [&ordered_faces, &batches](std::uint32_t address) {
            const auto batch = batches.find(address);
            if (batch == batches.end()) {
                return;
            }
            for (const auto& face : batch->second->faces) {
                ordered_faces.push_back(&face);
            }
        };
        std::unordered_set<std::uint32_t> active;
        std::function<void(std::uint32_t)> traverse = [&](std::uint32_t address) {
            if (address == 0 || !active.insert(address).second) {
                return;
            }
            const auto leaf = leaves.find(address);
            if (leaf != leaves.end()) {
                append_batch(leaf->second->face_batch_address);
                active.erase(address);
                return;
            }
            const auto node = nodes.find(address);
            if (node == nodes.end()) {
                active.erase(address);
                return;
            }

            bool plane_visible = false;
            if (node->second->visibility_index < shape.visibilities.size()) {
                const auto& visibility = shape.visibilities[node->second->visibility_index];
                if (visibility.a < visibility_projected.size()
                    && visibility.b < visibility_projected.size()
                    && visibility.c < visibility_projected.size()) {
                    plane_visible = face_visible(visibility);
                }
            }

            if (plane_visible) {
                traverse(node->second->fallthrough_address);
                append_batch(node->second->face_batch_address);
                traverse(node->second->alternate_address);
            } else {
                traverse(node->second->alternate_address);
                traverse(node->second->fallthrough_address);
            }
            active.erase(address);
        };
        traverse(shape.bsp_root_address);
    }

    for (const auto* face_pointer : ordered_faces) {
        const auto& face = *face_pointer;
        if (pose.explosion_progress == 0U && face.visibility_index >= 0
            && static_cast<std::size_t>(face.visibility_index) < shape.visibilities.size()) {
            const auto& visibility = shape.visibilities[
                static_cast<std::size_t>(face.visibility_index)];
            if (visibility.a >= visibility_projected.size()
                || visibility.b >= visibility_projected.size()
                || visibility.c >= visibility_projected.size()) {
                continue;
            }
            if (!face_visible(visibility)) {
                continue;
            }
        }

        const auto material = face_material(
            shape, face, pose.colour_frame, depth_band, light, pose,
            next_colour_warp_word(), settings_.colour_index_base);
        const auto face_offset = explosion_offset(face, pose);
        if (face.sprite) {
            if (material.texture != nullptr && face.vertex_indices.size() == 1U
                && face.vertex_indices[0] < visibility_projected.size()
                && visibility_projected[face.vertex_indices[0]].visible) {
                auto centre = raster_vertices[face.vertex_indices[0]];
                centre.x += face_offset.x;
                centre.y += face_offset.y;
                centre.z += face_offset.z;
                if(primitives) {
                    if(centre.z>=32) {
                        const int width=int(material.texture->u_mask)+1;
                        const auto z=std::uint16_t(rounded_word(centre.z));
                        const int increment=std::clamp((int(z)*(width==64?128:256))>>8,1,32767);
                        ShapePrimitive primitive;primitive.kind=ShapePrimitiveKind::sprite;
                        primitive.material=material;
                        // The source sprite's inclusive left..right span
                        // still draws one texel when integer half_extent=0.
                        primitive.sprite_half_extent=(double(width*128/increment)+.5)*centre.z/settings_.focal_length;
                        primitive.vertices.push_back({{centre.x,centre.y,centre.z},{}});
                        primitives->primitives.push_back(std::move(primitive));
                    }
                    continue;
                }
                // Sprite faces are texel art too; see the simple_scaled_sprite
                // branch. The polygon faces around them stay geometry.
                const ScopedLayer sprite_layer{target, PixelLayer::two_d};
                draw_textured_sprite(target, project_point(centre,
                    settings_.focal_length, raster_word_exact,
                    raster_pose.vanish_x, raster_pose.vanish_y,
                    raster_pose.subpixel_projection),
                    *material.texture, settings_.colour_index_base);
            }
            continue;
        }
        std::vector<Vec3> camera_polygon;
        camera_polygon.reserve(face.vertex_indices.size());
        bool valid = true;
        bool any_behind = false;
        for (const auto index : face.vertex_indices) {
            if (index >= transformed_vertices.size()) {
                valid = false;
                break;
            }
            auto point = raster_vertices[index];
            point.x += face_offset.x;
            point.y += face_offset.y;
            point.z += face_offset.z;
            any_behind = any_behind || point.z < 0.0;
            camera_polygon.push_back(point);
        }
        if (!valid || camera_polygon.size() < 2) {
            continue;
        }

        auto surface = SurfaceSample{};
        if (surfaces != nullptr) {
            auto normal_pose = pose;
            normal_pose.x = 0.0;
            normal_pose.y = 0.0;
            normal_pose.z = 0.0;
            normal_pose.scale = 1.0;
            const auto transformed_normal = rotate(face.normal, normal_pose, 0U);
            const auto normal_length = std::sqrt(
                transformed_normal.x * transformed_normal.x
                + transformed_normal.y * transformed_normal.y
                + transformed_normal.z * transformed_normal.z);
            if (normal_length > 0.0001) {
                surface.normal_x = static_cast<float>(
                    transformed_normal.x / normal_length);
                surface.normal_y = static_cast<float>(
                    transformed_normal.y / normal_length);
                surface.normal_z = static_cast<float>(
                    transformed_normal.z / normal_length);
            }
            surface.depth = static_cast<float>(std::accumulate(
                camera_polygon.begin(), camera_polygon.end(), 0.0,
                [](double total, const Vec3& point) { return total + point.z; })
                / static_cast<double>(camera_polygon.size()));
        }

        std::vector<TexturePoint> clipped_uv;
        if (any_behind && material.texture != nullptr) {
            if (!settings_.clip_textured_faces || camera_polygon.size()<3) continue;
            // SF2 M3DCLIPTEXTUREMAP. Traverse the same edges in the same
            // order as clip_near_polygon, carrying the UV at each crossing.
            const auto& uv=material.texture->coordinates;
            for(std::size_t i=0;i<camera_polygon.size();++i) {
                const auto j=(i+1)%camera_polygon.size();
                const double z=camera_polygon[i].z, next=camera_polygon[j].z;
                const auto& a=uv[i%uv.size()];
                const auto& b=uv[j%uv.size()];
                if(z>=0)clipped_uv.push_back({double(a.u),double(a.v)});
                if((z>=0)!=(next>=0)) {
                    const auto t=z/(z-next);
                    clipped_uv.push_back({std::lerp(double(a.u),double(b.u),t),
                                          std::lerp(double(a.v),double(b.v),t)});
                }
            }
        }

        if (camera_polygon.size() == 2U) {
            if (!clip_near_line(
                    camera_polygon[0], camera_polygon[1],
                    raster_word_exact)) {
                continue;
            }
        } else if (any_behind) {
            camera_polygon = clip_near_polygon(
                camera_polygon, raster_word_exact);
            if (camera_polygon.size() < 3U) continue;
        }

        if(plane!=ClipPlane{}) {
            const auto minimum=camera_polygon.size()==2?2U:3U;
            if(material.texture && clipped_uv.empty()) {
                const auto& uv=material.texture->coordinates;
                for(std::size_t i=0;i<camera_polygon.size();++i) {
                    const auto& coord=uv[i%uv.size()];
                    clipped_uv.push_back({double(coord.u),double(coord.v)});
                }
            }
            clip_model_plane(camera_polygon,plane,material.texture?&clipped_uv:nullptr);
            if(camera_polygon.size()<minimum)continue;
        }
        std::vector<ScreenPoint> polygon;
        polygon.reserve(camera_polygon.size());
        for (const auto& point : camera_polygon) {
            polygon.push_back(project_point(
                point, settings_.focal_length,
                raster_word_exact, raster_pose.vanish_x,
                raster_pose.vanish_y, raster_pose.subpixel_projection));
        }

        if (polygon.size() == 2) {
            if(primitives) {
                ShapePrimitive primitive;primitive.kind=ShapePrimitiveKind::line;
                primitive.material=material;primitive.material.texture=nullptr;
                for(const auto& point:camera_polygon)
                    primitive.vertices.push_back({{point.x,point.y,point.z},{}});
                primitives->primitives.push_back(std::move(primitive));
                continue;
            }
            if (!clip_screen_line(
                    polygon[0], polygon[1], target,
                    raster_word_exact)) {
                continue;
            }
            const StoredRasterScope raster{target, settings_.render_scale};
            scale_to_stored(polygon[0], settings_.render_scale);
            scale_to_stored(polygon[1], settings_.render_scale);
            draw_line(target, polygon[0], polygon[1], material.colour,
                settings_.colour_index_base, settings_.render_scale, settings_.wireframe_thickness);
            continue;
        }

        double signed_area = 0.0;
        for (std::size_t index = 0; index < polygon.size(); ++index) {
            const auto& a = polygon[index];
            const auto& b = polygon[(index + 1U) % polygon.size()];
            signed_area += a.x * b.y - b.x * a.y;
        }
        if (axis_diagnostics) {
            PolygonRenderDiagnostics trace;
            for (const auto& point : camera_polygon) trace.camera.push_back({point.x,point.y,point.z});
            for (const auto& point : polygon) trace.projected.push_back({point.x,point.y});
            trace.signed_area=signed_area;
            axis_diagnostics->polygons.push_back(std::move(trace));
        }

        if (settings_.backface_culling && !face.sprite && signed_area >= 0.0) {
            continue;
        }
        if(primitives) {
            ShapePrimitive primitive;primitive.material=material;
            for(std::size_t index=0;index<camera_polygon.size();++index) {
                const auto& point=camera_polygon[index];
                ShapePrimitiveVertex vertex;vertex.camera={point.x,point.y,point.z};
                if(material.texture) {
                    const auto uv=material.texture->coordinates[index%material.texture->coordinates.size()];
                    const auto coord=clipped_uv.empty()?TexturePoint{double(uv.u),double(uv.v)}:clipped_uv[index];
                    vertex.uv={coord.u+pose.texture_scroll_x,coord.v+pose.texture_scroll_y};
                }
                primitive.vertices.push_back(vertex);
            }
            primitives->primitives.push_back(std::move(primitive));
            continue;
        }
        std::vector<RasterVertex> raster_polygon;
        raster_polygon.reserve(polygon.size());
        for (std::size_t index = 0; index < polygon.size(); ++index) {
            auto texture = TexturePoint{};
            if (material.texture != nullptr) {
                const auto& coordinate = material.texture->coordinates[
                    index % material.texture->coordinates.size()];
                texture = clipped_uv.empty()?TexturePoint{double(coordinate.u),double(coordinate.v)}:clipped_uv[index];
            }
            raster_polygon.push_back({polygon[index], texture});
        }
        const bool perspective=material.texture && settings_.clip_textured_faces &&
            !raster_word_exact && std::any_of(polygon.begin(),polygon.end(),
                [&](const auto& p){return p.z!=polygon.front().z;});
        if(perspective)for(auto& v:raster_polygon) {
            const double q=1./(v.point.z>0.?v.point.z:1.);
            v.texture.u*=q;v.texture.v*=q;v.point.z=q;
        }
        raster_polygon = clip_screen_polygon(
            std::move(raster_polygon), target, raster_word_exact);
        if (raster_polygon.size() < 3U) continue;
        const StoredRasterScope raster{target, settings_.render_scale};
        for (auto& vertex : raster_polygon) {
            scale_to_stored(vertex.point, settings_.render_scale);
        }
        if (material.texture == nullptr) {
            fill_source_polygon(target, raster_polygon, material.colour,
                settings_.colour_index_base, pose,
                settings_.render_scale > 1U, surfaces, surface);
        } else {
            fill_source_textured_polygon(target, raster_polygon,
                *material.texture, pose.texture_scroll_x, pose.texture_scroll_y,
                settings_.colour_index_base, settings_.render_scale > 1U || settings_.clip_textured_faces,
                perspective, surfaces, surface);
        }
    }
}

} // namespace starfox::render
