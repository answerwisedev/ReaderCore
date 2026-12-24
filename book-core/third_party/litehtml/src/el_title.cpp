#include "el_title.h"
#include "document.h"
#include "document_container.h"

litehtml::el_title::el_title(const std::shared_ptr<document>& doc) : html_tag(doc)
{

}

void litehtml::el_title::parse_attributes()
{
	// Its text belongs to the package, not to the page.
}

