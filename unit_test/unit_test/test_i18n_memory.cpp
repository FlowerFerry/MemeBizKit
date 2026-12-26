#include <mmbkpp/i18n/catalog.h>

#if MMBKPP_I18N_ENABLE_SQLITE || defined(SQLITE_VERSION)
#error "The in-memory catalog must build without SQLite headers"
#endif

#include <catch2/catch.hpp>

TEST_CASE("in-memory catalog resolves regional fallbacks and context without SQLite", "[i18n]")
{
    using namespace mmbkpp::i18n;
    fast_catalog_builder builder;
    builder.add(make_tag("de"), "", "File", "Datei");
    builder.add_plural(make_tag("de"), "menu", "File", {"Dokument", "Dokumente"});
    builder.add(make_tag("de-AT"), "", "File", "Akt");
    auto catalog = builder.build();
    REQUIRE(catalog);
    catalog->set_default_language(make_tag("de-AT"));

    CHECK(catalog->tr("File") == "Akt");
    CHECK(catalog->tr(make_tag("de-CH"), "File") == "Datei");
    CHECK(catalog->tr_ctx_n("menu", "File", "Files", 1) == "Dokument");
    CHECK(catalog->tr_ctx_n("menu", "File", "Files", 2) == "Dokumente");
    CHECK(catalog->tr_ctx_n("other", "File", "Files", 2) == "Files");
}
