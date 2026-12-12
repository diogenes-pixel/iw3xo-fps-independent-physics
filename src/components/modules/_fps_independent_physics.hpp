#pragma once
namespace components
{
    class _fps_independent_physics final : public component
    {
    public:
        _fps_independent_physics();
        const char* get_name() override { return "_fps_independent_physics"; }
    };
}
