#pragma once
// Draws preview.png from the chosen theme zip, scaled into its box.
class GUIFoxPreview : public GUIObject, public RenderObject {
public:
	GUIFoxPreview(xml_node<>* node) : GUIObject(node), mImage(NULL), mRev(-1) {
		if (node) LoadPlacement(node->first_node("placement"), &mRenderX, &mRenderY, &mRenderW, &mRenderH);
		Load();
	}
	virtual ~GUIFoxPreview() { if (mImage) res_free_surface(mImage); }
	virtual int Render(void) {
		if (!isConditionTrue() || !mImage) return 0;
		int w = gr_get_width(mImage), h = gr_get_height(mImage);
		gr_blit(mImage, 0, 0, w, h, mRenderX + (mRenderW - w) / 2, mRenderY + (mRenderH - h) / 2);
		return 0;
	}
	virtual int Update(void) { return Load() ? 2 : 0; }
private:
	bool Load() {
		int rev = DataManager::GetIntValue("fox_ctheme_rev");
		if (rev == mRev) return false;
		mRev = rev;
		if (mImage) res_free_surface(mImage);
		mImage = NULL;
		gr_surface full = NULL;
		if (access("/tmp/fox_ctheme_preview.png", R_OK) != 0 ||
		    res_create_surface("/tmp/fox_ctheme_preview.png", &full) != 0 || !full) return true;
		float sw = (float)mRenderW / gr_get_width(full), sh = (float)mRenderH / gr_get_height(full);
		float scale = sw < sh ? sw : sh;
		if (res_scale_surface(full, &mImage, scale, scale) != 0) mImage = NULL;
		res_free_surface(full);
		return true;
	}
	gr_surface mImage;
	int mRev;
};
