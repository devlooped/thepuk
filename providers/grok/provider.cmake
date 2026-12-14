# Grok Bot: your Grok Bot bots, through your account in the Grok Bot app (providers/providers.cmake). On by default;
# extenders building without Grok Bot can set -DTHEPUK_GROK=0.
if(NOT DEFINED THEPUK_GROK)
    set(THEPUK_GROK ON)
endif()
