#version 450
layout(location = 0) out vec4 outColor;

void main()
{
    /* Expected UNORM8 value: (64, 128, 191, 255). The clear color is red,
       so a pass requires the pipeline draw to overwrite the attachment. */
    outColor = vec4(64.0 / 255.0, 128.0 / 255.0, 191.0 / 255.0, 1.0);
}
